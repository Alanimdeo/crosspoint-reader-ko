# Bluetooth keyboard

CrossPoint can pair a Bluetooth Low Energy (BLE) HID keyboard. The **Bluetooth
Keyboard** mode decides where it types: **AI and notes** in the Ask AI question and in
[notes](notes.md), or **All text fields** in library search, Wi-Fi SSID and
password, OPDS and KOReader settings, file and bookmark rename, Ask AI, and notes.

The firmware already owns one BLE HID host for page-turner remotes
(`lib/BlePageTurner`, built on the SDK's `BleKeyboardHost`). A keyboard uses the
same radio, pairing screen, bonds, and heap rules; it only adds a text path for
the decoded keys.

## Pair a keyboard

1. Open **Settings → Connectivity → Bluetooth Devices**. Turn on **Bluetooth Page
   Turner** for a remote, and set **Bluetooth Keyboard** to **AI and notes** or
   **All text fields** for a keyboard. Either switch starts the radio for pairing.
2. Open **Scan for Devices**, pick the keyboard, and wait for it to link. The
   scan list shows named HID devices, which includes keyboards.
3. If the keyboard asks for a pairing code, the screen shows the six-digit code
   while it pairs. Type that code on the keyboard.
4. Open any text field. The radio starts for that screen and the keyboard links
   again; the first keystrokes before the link is up are ignored.

The same device list is used for remotes and keyboards. The last paired device
becomes the chosen peer; with the default reconnect mode the radio tries every
bonded device, so a keyboard and a remote can both stay paired. Keep the one
you are not using switched off, or expect the radio to link the first one that
advertises.

## Choose when it runs

**Bluetooth Page Turner** and **Bluetooth Keyboard** are independent switches:

| Page turner | Keyboard | Result |
| --- | --- | --- |
| Off | AI and notes | The radio starts only in the Ask AI question and in a note; reading has no radio. |
| Off | All text fields | The radio starts in every text field; reading has no radio. |
| On | Off | The page turner runs in the reader; text fields use the on-screen keyboard. |
| On | AI and notes / All text fields | Both features are enabled; one BLE device links at a time. |
| Off | Off | The radio stays off. Turn one switch on to scan or pair. |

**AI and notes** means the Ask AI question field, including questions submitted as
a task, and the note editor. The field must be the open screen: sitting in the AI
menu, the task list, or the note list does not start the link until the question
field or a note opens. Library search, Wi-Fi,
OPDS, KOReader, and rename fields do not start the keyboard link in that mode.
**All text fields** covers every text field.

The settings screen starts the radio when either switch is on, so pairing works
with only the keyboard enabled. An existing settings file with the page turner
enabled and no keyboard mode reads as **All text fields** (the behavior it had
before this switch existed); a disabled page turner stays off. A new install
starts with both off.

## Typing

- Printable keys follow the US HID layout. The on-screen layout does not
  translate a physical key, except for the Korean layer: use that layer for
  Hangul, not for Cyrillic or Arabic.
- With the Korean 2-beolsik layout active, letters compose Hangul through the
  same composer as the on-screen keys. Shift produces the double consonants.
  The keyboard's own 한/영 key (HID LANG1/LANG2) and the on-screen 한/영 key
  both switch between Korean and Latin; the physical key does nothing while a
  Latin-only layout is selected.
- URL fields stay ASCII, the same rule as the on-screen keyboard, so Korean
  composition is off there.
- **Enter** finishes the field, **Escape** cancels, **Backspace** and
  **Delete** edit, Left/Right move the cursor, and Home/End jump to either
  end. Up/Down and PageUp/PageDown do nothing in a one-line field. Ctrl, Alt,
  and GUI chords are ignored.
- In a note, **Enter** starts a new line, **Escape** saves and closes, Up/Down
  move by line, PageUp/PageDown by page, and Home/End to either end of the line.
- Caps Lock is not tracked; use Shift for upper case.
- Password fields start in Latin and stay masked; the on-screen reveal button
  still works.

## Limits

- **BLE only.** The ESP32-C3 and ESP32-S3 have no Bluetooth Classic (BR/EDR)
  radio. A Classic-only keyboard cannot pair with the device.
- **Heap.** The BLE stack takes about 50 KB while the text screen is open. If
  the internal heap or its largest block is below the radio's start rule
  (`RadioPolicy.h`), the keyboard does not start and the on-screen keyboard
  remains available. The radio stops when the screen closes.
- **Battery.** The keyboard screen already prevents auto-sleep; a note does so for
  five minutes after the last input. While a
  keyboard is linked, the radio stays up and the CPU is held at full speed, so
  close the screen when you are done. With nothing linked it stops after 30
  seconds, even while the SDK retries a sleeping keyboard; the on-screen
  keyboard stays usable, and reopening the field retries the link.
- **One connection.** The SDK is configured for a single HID link, the same
  link a page-turner remote uses. Typing and page turning do not run on two
  devices at once. If a page-turner remote links while a text field is open,
  its arrow/Enter/Escape keys act on the field (and can submit or cancel it);
  switch off the device you are not using.

## Troubleshooting

| Symptom | Check |
| --- | --- |
| The keyboard is not in the scan list | It must advertise BLE HID; Classic-only devices never appear. Wake it and scan again. |
| Pairing asks for a code but none is shown | The code is shown in the Bluetooth screen's status line while connecting. Keep that screen open until the link is up. |
| The keyboard links but typing does nothing | The field must be a text-entry screen (`KeyboardEntryActivity`); the reader and lists do not take text. Close and reopen the field after pairing. |
| The keyboard does not start in a field | Check **Bluetooth Keyboard**: **Off** never starts it; **AI and notes** starts it only in Ask AI and notes. The settings screen itself needs one switch on before it can scan. |
| Typing works only in Ask AI and notes | **Bluetooth Keyboard** is **AI and notes**. Set **All text fields** to start the radio in search, Wi-Fi, OPDS, and rename fields too. |
| Typing works only on the first screen | The radio stops on every screen change. It restarts on the next eligible text field; wait a second for the link. |
| Nothing happens and the heap is low | The radio refused to start for memory. Close a large book or the AI chat preview and reopen the field, or use the on-screen keyboard. |
