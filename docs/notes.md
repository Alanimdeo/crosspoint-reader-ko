# Notes

Notes is a small text editor for short notes on the device. It is a fork-only
feature: the upstream [scope](../SCOPE.md) excludes notepads.

## Open it

**Home → Tools → Notes.** The first row starts a new note. The other rows are
your notes, named after their first line. New notes come first. Hold **Confirm** for one
second on a note (or long-press its row on a touch device) to delete it.

## Write on the device

A new note opens with the on-screen keyboard. An existing note opens in the
**text view**, where the text uses the whole screen.

| Action | Keyboard view | Text view |
| --- | --- | --- |
| Type | Choose a key with the buttons | Type on a Bluetooth keyboard |
| New line | The **Enter** key | Enter on a Bluetooth keyboard |
| Move the cursor | Open the text view | Left/Right by character, side buttons by line |
| Change the view | Hold **Up** | Press **Confirm** |
| Erase | **DEL**; hold it to erase from the cursor to the start of its line | Backspace or Delete on a Bluetooth keyboard |
| Save and close | **Back** | **Back** or Escape |

On a touch device, tap the text to place the cursor and swipe it to move by a
page.

Korean input works as in any other text field: enable the **Korean** layout under
**Settings → System → Keyboard layouts**. The status line shows **한** or **A**.

To type on a Bluetooth keyboard, set **Bluetooth Keyboard** to **AI and notes** or
**All text fields**; see [Bluetooth keyboard](bluetooth-input.md).

### Saving

There is no Save button. A note is saved after a five-second pause, on **Back**,
before sleep, and when the screen closes. If the SD card cannot be written, the
status line says so and the note stays open. While that message shows, **Back**
tries once more and then closes the note even if it is not saved. A new note with no text is not saved.

## Edit in a browser

Start **File Transfer**, open the address shown on the screen, and choose
**Notes**. The page lists the notes and can create, edit, and delete them. Press
**Save** or Ctrl+S; the page does not save by itself.

If the note changed after the page loaded it, saving does not overwrite the newer
text. The page offers to save your text as a new note instead.

The HTTP API is described in
[Webserver Endpoints](webserver-endpoints.md#notes-api).

## Files and limits

- Notes are plain UTF-8 text files in `/notes` on the SD card, named
  `note-0001.txt` and up. You can copy other `.txt` files there. A name can be up
  to 96 bytes long and must not start with a dot.
- A note holds up to 8 KB (about 2,700 Korean syllables or 8,000 English
  letters). Larger files are listed, but open only from **Browse Files**.
- The list is sorted by file name, highest first, and shows 100 files. Keep fewer
  than 200 files in `/notes`: the device reads only the first 200.
- Notes do not appear in Recent Books or in the Library.
- The device may go to sleep after five minutes without input in an open note,
  plus the **Time to Sleep** setting. The note is saved first.
