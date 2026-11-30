# Penumbra 1.14

An ambient space-drone synth for the M-VAVE FM-1, by Lunar Eclipse Forge. 1.14 sends the loop out over MIDI, so a
DAW can record it.

**Package:** `penumbra-1.14.fwsc`, identity `FM-1_73011400`. It carries the update loader, so leaving Penumbra
again, for another firmware or M-VAVE's own, is always possible. **Coming from 1.13 or earlier:** everything comes
over as it was; journeys are still format 13.

## The loop's notes, out

SYSTEM has a new row under MIDI NOTES OUT: **LOOP NOTES OUT**, off as made. On, the loop's notes go out as they
play, every layer's, on a channel of their own: MIDI CHANNEL + 2 (channel 3 by default; the row shows it).

- Each note carries the velocity it was played at (through its layer's LEVEL), its layer's octave, and the scene's
  key as the loop follows it.
- Every note gets its note-off: as its layer lets it go, when a layer is muted, when the setting or the MIDI
  channel changes, and when the clock stops.
- Penumbra does not listen on that channel, so a DAW recording the loop on a track of its own can send it back
  without anything playing twice. A DAW track taking every channel records the loop with the hands; one set to
  channel 1 takes the hands alone.

## Good to know

- SYSTEM's rows after MIDI NOTES OUT are one further down.

GPL-3.0-only. Built on Felucca (Leo Kuroshita, Hügelton Instruments) and X0X (Charles Vestal); see
LICENSING.md.
