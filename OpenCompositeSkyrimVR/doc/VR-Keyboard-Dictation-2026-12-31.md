# Speaking on the VR keyboard

A microphone button on the VR keyboard. Press it, speak, press it again: the words are typed at the caret.

OCU does not record or transcribe anything itself. SkyrimNet does, with the microphone and the speech-to-text the player set up there.

## When the button is there

Only while SkyrimNet can listen. OCU looks for `SkyrimNet.dll` in the game's process and for these exports, and asks `PublicCanListen` about once a second while the keyboard is open:

- `PublicCanListen`
- `PublicStartListening`
- `PublicStopListening`
- `PublicCancelSpeechToText`

If one is missing (no SkyrimNet, or an older one), or SkyrimNet's speech-to-text is off, not set up, or not allowed for other plugins, there is no button and the keyboard is unchanged. OCU does not link against SkyrimNet and has no setting for this.

## What it shows

| Button | Meaning | A press |
|---|---|---|
| SPEAK | ready | starts listening |
| LISTENING, red | the microphone is on, for up to 60 seconds | stops, and writes |
| WRITING | the words are on their way | gives up |
| NO SPEECH, MIC BUSY, FAILED | why nothing was written, for a moment | tries again |

Closing the keyboard cancels a recording and gives the microphone back.

## How it types

- As characters only, never as key presses: spoken words cannot trigger the game's hotkeys, in VR MODE or PC MODE.
- At the caret, up to the length the game allows, with a space in front where one is needed.
- One line. Enter is never sent, so a console command waits for the player.
- Phrases of up to four words lose the full stop speech-to-text ends them with. They are names and searches. Speaking on right after puts it back.

## Where the button is

Left of LOCK. Keyboard Studio layouts may have something there, so the button looks for a free place: first in LOCK's row, then in the others, then as an icon without its label. A layout without any free place gets no button.

## Code

`OpenOVR/Misc/Keyboard/KeyboardDictation.*` holds the state and the calls. SkyrimNet is called on a worker thread only, so no frame waits for it. The thread starts with the first keyboard that finds SkyrimNet.

Tests: target `OCUKeyboardDictationTest`, against a stand-in for SkyrimNet.
