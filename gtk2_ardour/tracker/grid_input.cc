/*
 * Copyright (C) 2015-2019 Nil Geisweiller <ngeiswei@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include <cctype>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <cmath>
#include <iterator>
#include <map>

#include <boost/algorithm/string.hpp>

#include "pbd/file_utils.h"
#include "pbd/i18n.h"
#include "pbd/memento_command.h"
#include "pbd/convert.h"

#include <cairomm/context.h>
#include <glibmm/main.h>
#include <pangomm/attributes.h>

#include <ytkmm/cellrenderercombo.h>
#include <ytkmm/tooltip.h>

#include "gtkmm2ext/actions.h"
#include "gtkmm2ext/gui_thread.h"
#include "gtkmm2ext/keyboard.h"
#include "gtkmm2ext/rgb_macros.h"
#include "gtkmm2ext/utils.h"

#include "widgets/tooltips.h"

#include "evoral/Note.h"
#include "evoral/midi_util.h"

#include "ardour/amp.h"
#include "ardour/midi_model.h"
#include "ardour/midi_patch_manager.h"
#include "ardour/midi_playlist.h"
#include "ardour/midi_region.h"
#include "ardour/midi_track.h"
#include "ardour/pannable.h"
#include "ardour/panner.h"
#include "ardour/parameter_descriptor.h"
#include "ardour/session.h"
#include "ardour/tempo.h"
#include "ardour/port_set.h"
#include "ardour/port.h"

#include "ardour_ui.h"
#include "axis_view.h"
#include "editor.h"
#include "midi_region_view.h"
#include "note_player.h"
#include "ui_config.h"

#include "midi_track_pattern_phenomenal_diff.h"
#include "track_all_automations_pattern_phenomenal_diff.h"
#include "track_toolbar.h"
#include "tracker_editor.h"
#include "tracker_utils.h"
#include "grid_priv.h"

using namespace Gtk;
using namespace Gtkmm2ext;
using namespace Glib;
using namespace ARDOUR;
using namespace ARDOUR_UI_UTILS;
using namespace PBD;
using namespace Editing;
using namespace Tracker;

bool
Grid::non_editing_key_press (GdkEventKey* ev)
{
	bool ret = false;

	switch (ev->keyval) {

	// Cursor movements
	case GDK_Up:
	case GDK_uparrow:
	case GDK_Down:
	case GDK_downarrow:
	case GDK_Left:
	case GDK_leftarrow:
	case GDK_Right:
	case GDK_rightarrow:
	case GDK_Tab:
	case GDK_Page_Up:
	case GDK_Page_Down:
	case GDK_Home:
	case GDK_End:
		ret = move_current_cursor_key_press (ev);
		break;

	// Modifier state is tracked by Gtkmm2ext::Keyboard.  Consume the Shift
	// key itself so it does not fall through to Ardour's bindings.
	case GDK_Shift_L:
	case GDK_Shift_R:
		ret = true;
		break;

	// Cell edit
	case GDK_Return:
		set_cursor (cursor.path, *to_col (cursor.col_idx), true);
		ret = true;
		break;

	case GDK_space:
	// NEXT: pass space to Ardour's Editor. Maybe the problem is that
	// signal_row_activated() is triggered or shit. Another option, perhaps, is
	// to overload Widget::on_key_press_event.
	//
	// See las feedback
	//
	// <las> nilg: YourTreeview.signal_key_press_event().connect (sigc::bind
	//       (gsigc::slot (ARDOUR_UI::instance(), &ARDOUR_UI::key_event_handler),
	//       dynamic_cast<Gtk::Window*> (get_top_level()))  [23:05]
	// <las> nilg: something like. it will forward the event through ardour's entire
	//       key handling mechanism, firing up shortcuts etc. as appropriate  [23:06]
	// <nilg> Wow, thanks, I'm gonna need to some time to parse that line ;-)
	// <las> nilg: you should *not* attempt to handle shortcuts etc. directly from
	//       your code. they must be done by creating actions and a binding set
	// <las> "when a key press event happens, call
	//       ARDOUR_UI::instance()->key_event_handler() with the event and the top
	//       level window we're in  [23:07]
	// <las> nilg: the rest happens automagically

	// More comments from las
	// <las> nilg: Gtk::Widget::get_top_level() returns the Gtk::Widget* that is
	//       uppermost in the parent/child heirachy in which the widget has been
	//       placed  [23:16]
	// <las> nilg: it should always be a Gtk::Window, but GTK itself doesn't require
	//       this (you might not have placed it in a window yet)
	// <las> nilg: do NOT copy how plugins handle keypresses, that it totally wrong
	//                                                                         [23:17]
	// <las> nilg: as mentioned, you need to define a set of actions, then a binding
	//       set
	// <las> nilg: binding sets can be associated with a specific widget and will be
	//       "activated" in preference to similar bindings at the global scope
	// <las> nilg: we do this now for MIDI editing, for example
	// <las> nilg: the arrow keys have global shortcuts/bindings, but there is a
	//       binding set that takes effect when editing a MIDI region  [23:18]
	// <las> nilg: we do not want any more ad-hoc key event handling code, we want
	//       less
	// <las> nilg: see Editor::register_midi_actions()  [23:21]
	// <las> nilg: it's slightly complex because it passes a ptr-to-method to
	//       Editor::midi_action() whose job is to call the method for every selected
	//       MIDI region
	// <las> nilg: and then see the bottom of gtk2_ardour/ardour.keys.in  [23:22]
	//
	// <nilg> OK, thanks las. May I ask why plugins handle keypresses wrong?  [23:25]
	// <nilg> Also, does Virtual MIDI Keyboard handle keypresses right?  [23:26]
	// <las> nilg: plugins are not integrated with our key handling system and we
	//       have to go to special lengths to allow them to work
	// <las> nilg: yes, the vmkbd does handle them directly. it's not unacceptable,
	//       but it's undesirable
	// <nilg> I see...  [23:27]
	// <las> nilg: the overriding design ethic needs to be that everything a user can
	//       do can be done via any mechanism, which means defining an action for it,
	//       and thus allowing keyboard bindings, MIDI, OSC, JSON all to drive that
	//       action
	// <las> nilg: in addition, we want a unified mechanism for users to be able to
	//       change any and all keyboard shortcuts/bindings, not something
	//       per-window/dialog/widget
	// <las> nilg: the current codebase is NOT perfect in this respect but we want to
	//       make it better, not worse
	// <las> nilg: note that the step entry dialog *does* use bindings the "right
	//       way"  [23:29]

	// Other hints:
	// 1. Study Virtual MIDI keyboard (acceptable but undesirable)
	// 2. Study plugins (although las says that it's completely wrong)
		std::cout << "TODO: pass space to Ardour's Editor" << std::endl;
		ret = false;
		break;

	default: {
		// On notes
		uint8_t pitch = pitch_key (ev);
		if (is_current_cursor_defined () && pitch < 128) {
			if (last_keyval != ev->keyval) { // Avoid key repeat
				play_note (cursor.mti, pitch);
			}
			ret = true;
		}
		break;
	}
	}

	return ret;
}

// Experiments on key bindings (and allows to completely by-pass TreeView
// default key-bindings)
bool
Grid::on_key_press_event (GdkEventKey* event)
{
	return false;
}

bool
Grid::non_editing_key_release (GdkEventKey* ev)
{
	// Make sure there is a current track
	if (!cursor.current_tp) {
		return false;
	}

	// Make sure it is a midi track
	if (!cursor.current_tp->is_midi_track_pattern ()) {
		return false;
	}

	// Release a possible on note
	uint8_t pitch = pitch_key (ev);
	if (pitch < 128) {
		release_note (cursor.mti, pitch);
		return true;
	}

	return false;
}

bool
Grid::key_press (GdkEventKey* ev)
{
	bool ret = false;

	// Modified keys are reserved for Ardour's configurable key-binding system
	// (the "Tracker" binding set).  Shift is excluded because the grid itself
	// uses it (e.g. Shift+Tab to step across tracks).
	const guint mod_mask = Gtkmm2ext::Keyboard::RelevantModifierKeyMask & ~(guint) Gdk::SHIFT_MASK;
	if ((ev->state & mod_mask) == 0) {
		ret = step_edit() ? step_editing_key_press (ev) : non_editing_key_press (ev);

		// Store last keyval to avoid repeating note during key repeat
		last_keyval = ev->keyval;
	}

	// If the grid did not handle the key, give Ardour's binding system a
	// chance.  This makes global bindings such as space (transport), undo,
	// save, etc. work while the tracker grid has focus, while keeping the
	// grid's own note and navigation keys local.  This does not propagate the
	// event back to the focus widget: the grid has already seen it, and doing
	// so could recurse through this handler.
	if (!ret) {
		ret = tracker_editor.activate_ardour_binding (ev);
	}

	return ret;
}

bool
Grid::key_release (GdkEventKey* ev)
{
	// Modifier state is tracked by Gtkmm2ext::Keyboard.  Consume the Shift
	// key itself so it does not fall through to Ardour's bindings.
	switch (ev->keyval) {
	case GDK_Shift_L:
	case GDK_Shift_R: return true;
	}

	bool ret = step_edit() ? step_editing_key_release (ev) : non_editing_key_release (ev);

	// Reset last keyval
	if (last_keyval == ev->keyval) {
		last_keyval = GDK_VoidSymbol;
	}

	return ret;
}

bool
Grid::mouse_button_event (GdkEventButton* ev)
{
	if (ev->button == 3) {
		// Right click: show the cut/copy/paste popup menu.
		tracker_editor.main_toolbar.popup_clipboard_menu (ev);
		return true;
	}

	if (ev->button == 1) {
		TreeModel::Path path;
		TreeViewColumn* col = 0;
		int cell_x, cell_y;
		if (!get_path_at_pos (ev->x, ev->y, path, col, cell_x, cell_y)) {
			// Click outside any row (e.g. below the last row): keep the
			// cursor where it is instead of clearing it with an empty path.
			grab_focus ();
			return true;
		}

		if (ev->type == GDK_2BUTTON_PRESS) {
			if (is_cell_defined (path, col)) {
				// Enter editing cell
				set_cursor (path, *col, true);
			}
		} else if (ev->type == GDK_BUTTON_PRESS) {
			if (is_cell_defined (path, col)) {
				set_current_cursor (path, col, true);
			} else {
				if (is_cell_defined (path, cursor.column)) {
					set_current_cursor (path, cursor.column, true);
				} else {
					set_current_row (path, true);
				}
			}
		}

		grab_focus ();
	}

	return true;
}

bool
Grid::time_view_button_event (GdkEventButton* ev)
{
	if (ev->button != 1) {
		return false;
	}

	if (ev->type == GDK_BUTTON_PRESS) {
		// The frozen time view has the same row model/adjustment as the
		// grid.  Only handle clicks in its bin window (i.e. on a row), not
		// on the column header or other child windows.  As with
		// Grid::mouse_button_event, the event coordinates are already
		// relative to the bin window, which is what get_path_at_pos()
		// expects.
		Glib::RefPtr<Gdk::Window> bin_window = time_view.get_bin_window ();
		if (bin_window && ev->window == bin_window->gobj ()) {
			TreeModel::Path path;
			TreeViewColumn* col = 0;
			int cell_x, cell_y;
			if (time_view.get_path_at_pos (ev->x, ev->y, path, col, cell_x, cell_y)) {
				// Move the row only: set_current_row() leaves
				// cursor.column/cursor.col_idx untouched, so the horizontal
				// cursor position is preserved.
				set_current_row (path, true);

				// set_current_row() only redraws the row background; the
				// cursor cell background and its step-edit underline are
				// drawn by set_current_col().  Repaint them if the cell at
				// the unchanged column is valid on the new row.
				if (is_current_col_defined () && is_cell_defined (path, cursor.column)) {
					set_current_col (cursor.column);
				}
			}
		}
	}

	// Keep keyboard focus on the grid, otherwise clicking the time column
	// would send subsequent arrow keys to the (passive) time view.  Consume
	// the event even for a header/empty-area click so the default TreeView
	// handler does not steal the focus back.
	grab_focus ();
	return true;
}

bool
Grid::scroll_event (GdkEventScroll* ev)
{
	// TODO change values if editing is active, otherwise scroll.
	return false;               // Silence compiler
}

bool
Grid::is_range_select_modifier_down () const
{
	return Gtkmm2ext::Keyboard::the_keyboard ().modifier_state () & Gtkmm2ext::Keyboard::RangeSelectModifier;
}
