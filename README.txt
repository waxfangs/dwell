DWELL 0.1.0 - Paulstretch for the TrimUI Brick Pro.

Pick a sound and let it dwell: the same moment, stretched out into a drone.
A second can last half an hour. Nothing is looped or sped up; every slice of
sound keeps its pitches but forgets exactly when they happened, so it melts
into a cloud that hangs there.

PUTTING IT ON
1. Download DWELL-for-Brick-Pro.zip from the Releases page and unzip it.
2. Copy the Apps folder onto the SD card (merge if asked).
3. Open DWELL from Apps. Sound goes to a USB adapter if one is plugged in,
   otherwise to the Brick's own jack.

YOUR SOUNDS
Put .wav files in Apps/DWELL/sounds (any rate, mono or stereo, 16/24/32-bit or
float). Anything FERRIC has mixed down (Apps/FERRIC/mixdowns) shows up on its
own. What you record in DWELL lands in Apps/DWELL/stretched, and is on the
list too, so you can stretch a stretch. Up to 10 minutes of a sound is loaded.
Two short demo sounds come with it.

THE LIST
Up / Down     choose            A    open it (it starts playing)
L1 / R1       a page at a time  SELECT  look for new files
Right         back to the sound you had open

PLAYING
B             play / stop
Up / Down     choose a setting  Left / Right  change it (hold Y: bigger steps)
A             FREEZE: stop moving through the sound and just hold this moment
X             LOOP: at the end, go round again (off: plays once and stops)
L1 / R1       scrub back / forward (hold Y: bigger jumps)
R2            DICE: roll new settings and a new spot. L2 puts the old ones back
START         REC: record what you hear to the STRETCHED folder (again to stop)
SELECT        back to the list
MENU          hold to quit

SETTINGS
STRETCH   1x to 2000x. 8x is a slow bloom; 100x and up is a drone.
WINDOW    the size of each slice. Big (65536, 131072) is smooth and dreamy.
          Small (4096, 8192) is grainy and answers your changes faster.
          Changes take a moment to be heard: about half a window.
SPREAD    smears nearby pitches together: shimmer, then wind and air.
PITCH     up or down in semitones (12 = an octave), without changing the length.
DRIFT     lets the stretch and the place in the sound wander by themselves.
LEVEL     the volume.

NOTES
- Stereo sounds keep their width: each side is stretched on its own.
- It is made to run for hours. It holds the processor at full speed (see
  full_speed in controls.cfg), so the battery goes down faster than usual.
- If it ever crackles, raise buffer in controls.cfg (1024), or use a
  smaller WINDOW.
- Logs: dwell-log.txt and launch-log.txt in the DWELL folder.
