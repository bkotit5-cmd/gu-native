# Multiplayer Moveset Visual Synchronization

This feature is an engine-level visual synchronization layer for moveset mods in multiplayer sessions.

## What it synchronizes

The normal MHGU network protocol continues to own player placement, action updates, hit detection, and damage. This feature adds a separate virtual-UDP channel for the visual motion call used by the hunter:

- Motion ID
- Starting animation frame
- Playback rate (a zero rate is changed to 1.0 in the remote visual copy so the animation can advance)
- FIFO-queued motion events so rapid calls do not overwrite one another before transmission or playback
- A short outgoing queue while waiting for a compatible peer handshake, and safe frame/rate defaults if the caller's stack arguments cannot be read
- The sender's current action state and action number, retained for diagnostics; a mismatch does not block visual-only motion playback after the peer passes fingerprint/session validation
- Clear/reset motion events (0xffff) are suppressed so they do not immediately cancel the custom animation

The receiving game applies the motion through the same game motion function to its remote hunter object. Capture happens at the original function boundary, after Forge/plugin wrappers have adjusted the arguments and immediately before the game routine runs. The channel is visual-only: it does not change movement position, hit registration, hit reports, monster HP, or damage.

MoveSync prioritizes execution of visual motion calls over exact animation alignment. Once a peer has passed the exact mod-fingerprint, protocol, session-nonce, and packet validation, action-state or action-number differences do not block playback. This covers the observed Rise-like drinking sequence (actions 1/85 and 1/87, motions 2243-2245) as well as other custom moves. Outgoing and incoming motion events use FIFO queues (64 entries); the receiver processes queued events in order, and queued events are retained for up to 5 seconds. Local events captured just before the peer handshake can be sent once a matching peer appears, provided they have not expired. If a queue fills, its oldest visual event is dropped so newer events can continue. If the motion ID is valid but the caller's frame/rate stack arguments are unreadable or invalid, the sender transmits frame 0 and rate 1.0 for the visual copy. A zero playback rate is also normalized to 1.0 only in the synchronized visual copy, not in the sender's own gameplay call. Motion-clear events (0xffff) are ignored so they cannot immediately stop the custom animation. The recent-motion SKIP optimization is disabled: every accepted queued event calls the common motion function. The receiver still needs a valid remote hunter object and writable guest stack, and packet/session, sequence, motion-ID, frame, and finite playback-rate validation remain active. The feature does not write the remote hunter's gameplay action state, movement, hit, or damage data. Visual motions may override flinches or look unusual, and normal game updates may still replace them. A MOTION_CALL log confirms the function was invoked; it cannot by itself guarantee that the game rendered the animation.

The channel uses the port's virtual UDP transport. It does not depend on F_AUX.

## Select the fingerprint manually

Move Sync uses one central allowlist:

**mods/movesync.txt**

This file is placed directly in the mods/ folder, beside the individual mod folders. It is created automatically the first time Move Sync initializes. **Do not create a movesync.txt inside each mod folder.**

You can manage whole-folder selections in **System > This menu > Move Sync mods**. The page lists installed mod folders; turn on only the enabled mods whose contents affect hunter moves or animations, then press the menu's Save command. The selection is written to the single central `mods/movesync.txt`. The page does not guess which mods affect moves: the player chooses them manually. A whole-folder selection includes all files below it, recursively, so unrelated HUD, texture, or quality-of-life files can also cause a mismatch.

For advanced motion-specific selection, `mods/movesync.txt` can still be edited manually with paths relative to the mods/ folder. The first path component must be the exact name of an enabled mod folder on that device; it is used only to locate the local folder and is **not included in the fingerprint**. The remaining relative paths and selected file bytes are fingerprinted. Therefore, Player 1 and Player 2 may use different local mod-folder names while still matching.

Example:

    # Only these selected paths contribute to the Move Sync fingerprint:
    SNS-Moveset/romfs/nativeNX/arc/player/cmd
    SNS-Moveset/romfs/nativeNX/arc/player/mot
    SNS-Moveset/romfs/nativeNX/plugins/sns_moves.nro

For a mod that uses the bare nativeNX/ layout, list that actual path instead, for example:

    SNS-Moveset/nativeNX/arc/player/mot

To select an entire mod folder, list only its local folder name. For example, Player 1 may put `SNS-Moveset` in mods/movesync.txt while Player 2 puts `My-SNS-Mod`. Both entries select the whole folder recursively. The folder names can differ, but the folder contents, internal relative paths, and selected-mod load order must correspond. Selecting a whole folder may fingerprint unrelated assets too. A plugin .nro can be selected individually or by selecting its containing nativeNX/plugins directory. When a selected .nro is found, Move Sync fingerprints the effective plugin binary Forge actually loaded after same-name RomFS overrides, not an inactive shadow copy. The diagnostic-only rgs_probe.nro is excluded.

Paths must point inside an enabled mod folder. Absolute paths, drive paths, and .. traversal are rejected. The selected mod components are processed in the actual mod load order; directory contents are sorted for deterministic hashing. Unselected mods are not fingerprinted, so add any mod folder that supplies or overrides a selected motion asset. The selection file itself and any old per-mod movesync.txt files are not fingerprint inputs.

Both players must use:
- The same Move Sync protocol/build.
- Equivalent selections in mods/movesync.txt: the local folder name may differ, but selected internal relative paths and file contents must match.
- Identical bytes for the selected files.
- The same relative load order among the selected mod folders. Folder names themselves do not need to match. If another mod overrides a selected motion asset, select the winning copy too.

After changing the Move Sync selection in the menu, editing mods/movesync.txt, changing selected assets, or changing the selected mod load order, press Save and restart the game on both devices so the fingerprint is rebuilt. A missing/invalid selected path, unloaded selected plugin, unreadable file, or scan-limit failure disables visual synchronization rather than accepting a partial fingerprint.

The scan is limited to 8,192 files and 512 MiB per selected component, with an aggregate cap of 16,384 files and 768 MiB. The latest outgoing motion is retried for up to 500 ms; outgoing and incoming FIFO queues hold up to 64 events, and receiver-side events expire after 5 seconds.

## Enable / disable

The feature has its own **System > Your game > Move Sync** On/Off setting. It is enabled by default and takes effect when settings are saved; no restart is required. **MoveSync log** is a separate diagnostic switch directly below Detailed log and does not turn the feature on or off.

## Automatic support and adapter boundary

Moveset mods that ultimately use the game's common hunter motion function (FN_MOTION, game 1.4.0 address 0x73A1DC) can use this shared path without a mod-specific patch. This includes mods that replace the motion assets and command tables but still ask the game to play the selected motion through that function.

This cannot automatically reproduce every possible mod implementation. A plugin that bypasses the common motion function, writes bones or pose data directly, maintains extra weapon/IK state, or uses its own animation runtime must provide an adapter for those extra values. The shared channel does not guess arbitrary plugin memory or execute a peer's plugin code remotely.

The function address is guarded against unexpected game code. If the expected game function or a recognized Forge trampoline is not present, the feature refuses to install its hook.

## Diagnostics

Enable **System > Your game > MoveSync log** to record the local fingerprint, each selected path component hash, the peer compatibility handshake (including 16-character fingerprint prefixes on mismatch), local motion capture, outgoing and received packets, sequence-rejected stale/duplicate/out-of-order packets (REJECT, rate-limited per peer and sequence), action-mismatch bypass diagnostics, zero-rate normalizations, argument fallbacks, suppressed clear events, FIFO queue depth/overflow, outgoing events held for peer handshake, expired queued events, and remote motion calls/failures. The selected component list is cached during startup; enabling MoveSync Log later prints that cached breakdown without rescanning mod files during gameplay.

When the switch is Off, packet and fingerprint detail is suppressed; errors that prevent fingerprinting or hook installation remain in the normal log. Unsupported protocol versions are reported once per peer slot/session nonce rather than once per HELLO packet. Protocol 5 is intentionally incompatible with protocol 4 and older versions; update every multiplayer client to the same MHGU Recomp build for the relaxed visual-playback and FIFO behavior. A fresh fingerprint mismatch remains an incompatible peer; it is not mislabeled as a timeout, and timeout is logged only after HELLO packets actually stop arriving.

A successful test should show a matching-peer handshake, a local capture, a TX on the sender, an RX on the receiver, then MOTION_CALL on the receiver. RATE_NORMALIZED confirms a zero playback rate was changed to 1.0 for the remote copy; CLEAR_SUPPRESSED confirms a reset event was ignored. ACTION_MISMATCH_BYPASS records a differing game action ID but does not block visual playback; VISUAL_ONLY_CALL confirms the motion function was called without changing the hunter's gameplay action state. WAIT lines now identify a missing remote hunter, not an action mismatch.

A useful two-player test is:

1. In each device's mods/movesync.txt, enter that device's own mod-folder name. The names may differ (for example, `SNS-Moveset` on Player 1 and `My-SNS-Mod` on Player 2).
2. Install identical selected mod contents and dependencies, and keep the same relative load order.
3. Join the same quest or hub. Confirm both clients report the same aggregate fingerprint and that each peer has matching move mods. Component log labels may show different local folder names; their SHA-256 prefixes should match.
4. Perform each custom move on player 1 and check the remote hunter on player 2, then reverse roles.
5. Temporarily change one selected file. The clients should report a fingerprint mismatch while normal multiplayer behavior remains unchanged.

## Status

Initial engine integration. It has not yet been verified in a two-device runtime session. Motion mods using non-standard pose paths still require adapter work.
