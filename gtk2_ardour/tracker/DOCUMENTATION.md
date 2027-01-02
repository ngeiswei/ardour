# Ardour Tracker Editor

## Overview

The Tracker editor is a [music tracker](https://en.wikipedia.org/wiki/Music_tracker)
integrated into Ardour. It allows to visualize and edit midi notes, controls and
plugin automations with a tracker style interface.

The important point is that it is fully integrated to Ardour in the sense that
any change on the pianoroll view will affect the tracker view and vice versa.

## Enter the Tracker Editor

To open the tracker editor select a set of regions, NEXT.

## Tracks

Like a traditional tracker, tracks are represented as vertical columns, time
running from the top to the bottom.  Each Ardour track corresponds to a group
of columns.

### Tracks and Regions panel

There is a panel on the right side of the tracker window that lists all tracks
and their regions and gives the ability to hide or show them in the tracker
editor.

The panel is hidden by default and can be brought up with `Alt+V` or via the
popup menu, and can be likewise hidden away.

## Columns

### Time column

The very first, left most, column represents the absolute time and always
remain visible.

### Channel column

In Dec mode, the channel column begins from 1, like in Ardour.  However, in
Hexadecimal mode, the channel column begins from 0.  For instance channel 1 is
displayed as channel 0 and channel 16 is displayed as channel F.

Beware that the spinner for the default channel remains in Dec mode.

### Note column

### Hints

The Tracker Editor provides a number of hints when the mouse cursor hovers over
certain elements of the grid and its parameters.

#### Cell


## Shortcut Keys

The tracker editor has a number of configurable keyboard shortcuts.  They are
active only while the tracker editor window has focus.  In the tables below,
`Ctrl` is Ardour's `Primary` modifier and `Alt` is the `Secondary` modifier;
on macOS these are `Command` and `Option` respectively.

Ardour's global shortcuts also remain active while the tracker grid has focus,
so for example `Space` starts and stops playback and the usual undo/save
shortcuts work.  The tracker's local note-entry and navigation keys take
precedence over global bindings with the same key, and text fields such as the
cell editor keep their normal typing and clipboard behaviour.

### Mode toggles

| Shortcut | Action |
|----------|--------|
| `Alt+E` | Toggle step editing |
| `Alt+C` | Toggle chord mode |
| `Alt+D` | Toggle overwrite default |
| `Alt+X` | Toggle overwrite existing |
| `Alt+S` | Toggle overwrite *** |
| `Alt+P` | Toggle playhead |
| `Alt+J` | Toggle jump |
| `Alt+W` | Toggle wrap |
| `Alt+F` | Toggle stationary |
| `Alt+H` | Toggle hexadecimal display |

### Panel visibility

| Shortcut | Action |
|----------|--------|
| `Alt+V` | Show or hide the Tracks and Regions panel |

### Value adjustments

`Ctrl` increases the value, `Ctrl+Shift` decreases it.

| Parameter | Increase | Decrease |
|-----------|----------|----------|
| Step size | `Ctrl+U` | `Ctrl+Shift+U` |
| Octave | `Ctrl+O` | `Ctrl+Shift+O` |
| Channel | `Ctrl+H` | `Ctrl+Shift+H` |
| Velocity | `Ctrl+E` | `Ctrl+Shift+E` |
| Delay | `Ctrl+D` | `Ctrl+Shift+D` |
| Precision | `Ctrl+P` | `Ctrl+Shift+P` |
| Position | `Ctrl+I` | `Ctrl+Shift+I` |
| Rows per beat | `Ctrl+B` | `Ctrl+Shift+B` |

The rows-per-beat shortcuts cycle through the allowed settings (1, 2, 3, 4,
5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28 and 32 rows per beat), stopping at the
first and last values.

### Cut, copy and paste

These operate on the selected subgrid (the rectangular selection made by
Shift-clicking and dragging over the grid), not on the system clipboard.  They
are also available from a popup menu, opened by right-clicking anywhere on the
tracker editor window (except where the right-click is already used, such as in
a cell being edited).

| Shortcut | Action |
|----------|--------|
| `Ctrl+X` | Cut the selected subgrid |
| `Ctrl+C` | Copy the selected subgrid |
| `Ctrl+V` | Paste |
| `Ctrl+Shift+V` | Paste overlay (paste without clearing existing content) |
| `Ctrl+L` | Interpolate the selected subgrid |

### Auditioning

| Shortcut | Action |
|----------|--------|
| `Ctrl+Enter` | Preview the current row |

**Preview the current row** plays every note shown on the row under the cursor,
in all visible note columns, and releases them when the row ends.  Hidden note
columns are skipped so what is heard matches what is displayed.

### Interpolation

The **Interpolate** entry in the popup menu linearly interpolates the numeric
values in the current subgrid selection.

Each selected column is interpolated independently.  For a column to be
processed, its **top and bottom selected rows must both contain an existing
value**: a note for channel, velocity and delay columns, or an automation event
for automation and automation-delay columns.  If either boundary is empty, that
column is left untouched.

- **Channel, velocity and delay** columns update only notes that already exist
  between the boundary notes.  No notes are created.  Note names/pitches are not
  interpolated.
- **Automation value** columns update existing events and create new events on
  empty cells between the boundary events.  New events are placed at the row
  position, without delay.
- **Automation delay** columns update the delay of existing automation events
  between the boundary events.  They never create new events, since a delay has
  no meaning without an automation value.

Values are interpolated linearly by row index, not by wall-clock time.  Integer
values (channel, velocity, delays and integer automation parameters) are
rounded to the nearest integer.  Undefined cells, cells showing `***`, and
columns that are not visible or editable are skipped.

Finally, note that this interpolation is independent of dynamical interpolation
that automations may have.

### Popup menu toggles

The popup menu also contains checkable items for each mode toggle, right below
the cut/copy/paste items: `Hexadecimal`, `Chord Mode`, `Overwrite Default`,
`Overwrite Existing`, `Overwrite ***`, `Playhead`, `Jump`, `Wrap` and
`Stationary`.
Each item shows whether the corresponding mode is enabled, can be used to
toggle it, and displays its shortcut (for example `Alt+H` for Hexadecimal; see the
mode toggles above).

A separate checkable item, **Tracks and Regions Panel**, appears below those
mode toggles and shows or hides the right-hand panel described above.

### Changing the shortcuts

The shortcuts are configurable with Ardour's keyboard shortcut system.  Open
the **Keyboard Shortcuts** window (from the **Window** menu) and select the
**Tracker** tab.  To change a shortcut, select the action in the list and then
press the desired key sequence.  To remove a shortcut, select the action and
click the **Remove shortcut** button.  The **Reset Bindings to Defaults**
button restores all shortcuts to the defaults listed above.

## Glossary

- *Pattern*: in Protracker a pattern in a table of rows, usually 64, and 4
  columns representing notes, samples, volumes and effects for each of the 4
  channels of the PAULA soundchip of the Amiga.  Each row corresponds to a time
  index, usually measuring quaters of beat since the start of the pattern, on
  the time line of that pattern.  In the context of the Ardour Tracker Editor
  however a pattern is any collection of timestamped events, such as notes,
  their attributes and automation values.  From the user's perspective a
  pattern can be viewed as a tracker-like representation of a region.  From the
  developer's perspective it is more fine-grained than that.

- *Grid*: the collection of all patterns of all selected regions for the Tracker
  Editor, represented as a whole table, in the same spirit as a pattern in
  Protracker.

- *Cell*: a particular cell on the tracker grid.

- *Location*: the place of a particular cell on the tracker grid.

- *Position*: may refer to a region position, or the digit of a number, in that
  case the position 0 corresponds to the unit digit, the position 1 corresponds
  to the ten digit, etc.  If the position is negative, then -1 corresponds on
  the tenth digit, -2 corresponds to the hundredth, etc.
