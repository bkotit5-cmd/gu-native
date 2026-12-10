# Multiplayer Moveset Visual Synchronization

This feature is an engine-level visual synchronization layer for moveset mods in multiplayer sessions.

## What it synchronizes

The normal MHGU network protocol continues to own player placement, action updates, hit detection, and damage. This feature adds a separate virtual-UDP channel for the visual motion call used by the hunter:

- Motion ID
- Starting animation frame
- Playback rate
- A short retransmission window to tolerate a dropped UDP datagram without replaying an old move indefinitely
- The hunter's current action state and action number, used as a safety gate

The receiving game applies the motion through the same game motion function to its remote hunter object. Capture happens at the original function boundary, after Forge/plugin wrappers have adjusted the arguments and immediately before the game routine runs. This also observes wrappers that call the original through the port's function-hook trampoline, rather than only seeing the wrapper's unmodified input. The channel is visual-only: it does not change movement position, hit registration, hit reports, monster HP, or damage.

The channel works over the port's virtual UDP transport, so it can use Local Play and supported crossplay transports without depending on F_AUX.

## Enable / disable

The feature has its own **System > Your game > Move Sync** On/Off setting. It is enabled by default and takes effect when settings are saved; no restart is required. **MoveSync log** is a separate diagnostic switch directly below Detailed log and does not turn the feature on or off.

## Matching mods are required

A peer is allowed to send motion state only after both games report the same SHA-256 fingerprint of their enabled move-affecting content, in effective mod load order. Both clients must also run the same MoveSync protocol; protocol 3 is not compatible with protocol 2 builds.

The fingerprint automatically includes only the standard hunter move data:
- Player command ARC assets
- Player motion ARC assets
- Player quest and weapon ARC assets
- Weapon ARC assets

It deliberately does **not** hash every Forge plugin or every ExeFS patch. Those folders often contain HUD, skin, quality-of-life, or other unrelated code, and hashing all of them can reject two players whose actual move data is identical. The known motion plugins `mhgu_rise_drink_test1.nro`, `rise_style.nro`, and `style_registry.nro` are included automatically; the diagnostic-only `rgs_probe.nro` is not.

A mod that changes hunter motion through another Forge plugin or an ExeFS patch must declare the relevant files in a text file named `movesync.txt` at that mod folder's root. Each non-comment line is a path relative to that mod folder. For example:

```text
# The plugin that changes hunter animations
romfs/nativeNX/plugins/my_moves.nro

# Or an ExeFS patch that changes hunter motion
exefs/my_moves.pchtxt
```

A directory may be listed to include all files beneath it. Do not list unrelated HUD, skin, audio, or quality-of-life plugins. The manifest and its listed files are read when MoveSync initializes; restart the game on both devices after adding or changing the manifest. The manifest is sorted before hashing, so line order does not matter. The log prints one fingerprint component per included mod, including its file count, size, and short SHA-256 prefix; compare these lines on both devices to locate a remaining mismatch. Missing manifest paths, invalid paths, unreadable files, or scan-limit failures fail closed and are reported explicitly.

The fingerprint ignores mod folder names and unrelated mod positions; the relative order of mods that actually contribute move data is preserved. A true move-content or order mismatch disables visual motion synchronization for that peer, but it does not block multiplayer or alter the normal game network protocol.

The scan is limited to 8,192 files and 512 MiB per mod, with an aggregate cap of 16,384 files and 768 MiB across enabled mods. Motion events are retransmitted for 500 ms at most, and queued events expire after 750 ms. These limits deliberately fail closed rather than accepting an incomplete fingerprint.

## Automatic support and adapter boundary

Moveset mods that ultimately use the game's common hunter motion function (FN_MOTION, game 1.4.0 address 0x73A1DC) can use this shared path without a mod-specific patch. This includes mods that replace the motion assets and command tables but still ask the game to play the selected motion through that function.

This cannot automatically reproduce every possible mod implementation. A plugin that bypasses the common motion function, writes bones or pose data directly, maintains extra weapon/IK state, or uses its own animation runtime must provide an adapter for those extra values. The shared channel does not guess arbitrary plugin memory or execute a peer's plugin code remotely.

The function address is guarded against unexpected game code. If the expected game function or a recognized Forge trampoline is not present, the feature refuses to install its hook.

## Diagnostics

Enable **System > Your game > MoveSync log** to record the local fingerprint, each included mod's component hash, the peer compatibility handshake (including 16-character fingerprint prefixes on mismatch), local motion capture, outgoing and received packets, sequence-rejected stale/duplicate/out-of-order packets (`REJECT`, rate-limited per peer and sequence), action-state waits, already-matching remote motions, expired pending motion drops, and remote motion applications/failures. The fingerprint component list is cached during startup; enabling MoveSync Log later prints that cached breakdown without rescanning mod files during gameplay. When the switch is Off, packet and fingerprint detail is suppressed; errors that prevent fingerprinting or hook installation remain in the normal log. Unsupported protocol versions are reported once per peer slot/session nonce rather than once per HELLO packet. Protocol 3 is intentionally incompatible with protocol 2: update every multiplayer client to the same MHGU Recomp build. A fresh fingerprint mismatch remains an incompatible peer; it is not mislabeled as a timeout, and timeout is logged only after HELLO packets actually stop arriving. This diagnostic toggle is independent of the **Move Sync** feature toggle and Detailed log, defaults to Off, and takes effect when settings are saved without restarting the game. Developers can still use `MHGU_LOG_MOVESYNC=1` as an environment-variable override. A successful test should show a matching-peer handshake, a local capture, a TX on the sender, an RX on the receiver, then either SKIP (the remote mod already played the same motion) or APPLY (MoveSync had to apply it). WAIT lines identify a missing remote hunter or an action-state mismatch that prevented playback.

A useful two-player test is:

1. Install the same MHGU Recomp build (MoveSync protocol 3) and the exact same versions of the moveset mod and its dependencies on both clients.
2. Join the same quest or hub and confirm both clients log that the peer has matching move mods.
3. Perform each custom move on player 1 and check the remote hunter on player 2, then reverse roles.
4. Repeat with a changed mod file or disabled mod. The clients should report a fingerprint mismatch and leave normal multiplayer behavior unchanged.

## Status

Initial engine integration. It has not yet been built or verified in a two-device runtime session. Motion mods using non-standard pose paths still require adapter work.
