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

void
Grid::scroll_to_current_row ()
{
	if (!model || cursor.path.empty () || cursor.row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	if (stationary ()) {
		// Center the current row.  GTK clamps the destination, so the first
		// and last rows stay at the top/bottom, and nothing scrolls when the
		// whole grid fits in the viewport.
		scroll_to_row (cursor.path, 0.5);
	} else {
		scroll_to_row (cursor.path);
	}
}

void
Grid::scroll_to_current_col ()
{
	if (!cursor.column) {
		return;
	}

	Gtk::Adjustment* hadj = tracker_editor.scroller.get_hadjustment ();
	if (!hadj) {
		return;
	}

	// The cell's x/width are in content coordinates; the adjustment value is
	// the content x currently at the left edge of the viewport.
	Gdk::Rectangle cell_rect;
	get_cell_area (cursor.path, *cursor.column, cell_rect);

	const double value = hadj->get_value ();
	const double page_size = hadj->get_page_size ();
	double new_value = value;

	if (cell_rect.get_x () < value) {
		new_value = cell_rect.get_x ();
	} else if (cell_rect.get_x () + cell_rect.get_width () > value + page_size) {
		new_value = cell_rect.get_x () + cell_rect.get_width () - page_size;
	}

	if (new_value != value) {
		hadj->set_value (new_value);
	}
}

void
Grid::set_current_cursor (RowIdx row_idx, TreeViewColumn* col, bool set_playhead, bool range_select_allowed)
{
	if (row_idx != BasePattern::INVALID_ROW) {
		set_current_cursor (to_path (row_idx), col, set_playhead, range_select_allowed);
	}
}

void
Grid::set_current_cursor (const TreeModel::Path& path, TreeViewColumn* col, bool set_playhead, bool range_select_allowed)
{
	// This reads the pattern (cell definitions, row ranges), so make sure a
	// redisplay coalesced from the model signals of the edit that just
	// happened has been applied first.
	flush_pending_redisplay ();

	// NEXT: maybe make sure not to recall if current already set

	// Make sure the cell is defined
	if (!is_cell_defined (path, col)) {
		return;
	}

	// Set current row and col, including selecting track, drawing row and
	// cursor
	set_current_row (path, set_playhead);
	set_current_col (col);

	// Horizontal scrolling is handled by horizontal_move_current_cursor ()
	// only.  Vertical moves, playhead following and redisplays must not move
	// the horizontal scrollbar.

	// Set selector source or destination.  Programmatic cursor moves (a
	// redisplay, the playhead dragging the cursor along) must not extend the
	// subgrid selection just because the range-select modifier happens to be
	// held, e.g. for a Ctrl+Shift shortcut.
	set_selector (path, col, range_select_allowed);

	// TODO: remove that when no longer necessary
	// Align track toolbar
	tracker_editor.grid_header->align ();
}

bool
Grid::is_current_col_defined () const
{
	// Besides being non-null, the column must still be the one currently
	// registered at cursor.col_idx.  This catches a stale pointer left over
	// from a schema rebuild even if some future code path forgets to
	// invalidate it.
	return cursor.column != 0 &&
		cursor.col_idx != BasePattern::INVALID_COL &&
		to_col (cursor.col_idx) == cursor.column;
}

bool
Grid::is_current_cursor_defined ()
{
	return is_current_col_defined () && is_cell_defined (cursor.path, cursor.column);
}

void
Grid::set_current_row (RowIdx row_idx, bool set_playhead)
{
	if (row_idx != BasePattern::INVALID_ROW) {
		set_current_row (to_path (row_idx), set_playhead);
	}
}

void
Grid::set_current_row (const Gtk::TreeModel::Path& path, bool set_playhead)
{
	// A click in the empty area below the last row (or a path left over from
	// a previous, larger pattern after the rows-per-beat was reduced) yields
	// an empty path.  A path pointing past the last row can also come from
	// row_at_beats() when the cursor is exactly on the end of the pattern.
	// Never store such a path: cursor.path must always address an existing
	// row, otherwise the next vertical move dereferences a null GtkTreePath
	// (--path[0] in vertical_move()).
	if (!model || path.empty ()) {
		return;
	}
	const int path_row_idx = to_row_index (path);
	if (path_row_idx < 0 ||
	    path_row_idx >= pattern.global_nrows ||
	    path_row_idx >= (int) model->children ().size ()) {
		return;
	}

	// Reset background color over the previous row
	redisplay_row_background (cursor.row, cursor.row_idx);

	// Unset underline over previous cursor
	unset_underline_current_step_edit_cell ();

	// Update current row
	cursor.path = path;
	cursor.row_idx = path_row_idx;

	cursor.beats = pattern.beats_at_row (cursor.row_idx);
	cursor.row = to_row (cursor.row_idx);

	// Display current row background color
	redisplay_current_row_background ();

	// Readjust scroller
	scroll_to_current_row ();

	// Update playhead accordingly
	if (set_playhead && tracker_editor.main_toolbar.playhead ()) {
		clock_pos = Temporal::timepos_t (pattern.sample_at_row (cursor.row_idx));
		skip_follow_playhead.push (cursor.row_idx);
		tracker_editor.session->request_locate (clock_pos.samples ());
	}

	// TODO: remove that when no longer necessary
	// Align track toolbar
	tracker_editor.grid_header->align ();
}

void
Grid::set_current_col (TreeViewColumn* col)
{
	// Remember the current mtp to update the current track and the
	// step editor
	cursor.previous_tp = cursor.current_tp;

	// Update current col
	cursor.column = col;
	cursor.col_idx = to_col_index (col);

	// Update current mti, mtp, cgi and types
	cursor.mti = to_mti (col);
	cursor.current_tp = pattern.tps[cursor.mti].get ();
	cursor.mri = pattern.to_mri (cursor.row_idx, cursor.mti);
	cursor.cgi = to_cgi (col);
	cursor.note_type = get_note_type (col);
	cursor.automation_type = get_automation_type (col);
	cursor.is_note_type = is_note_type (col);

	// Update selected track and step editor
	if (cursor.previous_tp != cursor.current_tp) {
		select_current_track();
		unset_step_editing_previous_track ();
		set_step_editing_current_track ();
	}

	// Now display current row cursor background colors
	redisplay_current_cursor ();

	// Set underline
	set_underline_current_step_edit_cell ();
}

bool
Grid::is_current_row_defined ()
{
	return 0 <= cursor.row_idx;
}

void
Grid::set_current_pos (int min_pos, int max_pos)
{
	int position = tracker_editor.main_toolbar.position;
	cursor.pos = TrackerUtils::clamp (position, min_pos, max_pos);
}

void
Grid::set_selector (const TreeModel::Path& path, const TreeViewColumn* col, bool range_select_allowed)
{
	RowIdx row_idx = to_row_index (path);
	ColIdx col_idx = to_col_index (col);
	if (range_select_allowed && is_range_select_modifier_down ()) {
		_subgrid_selector.set_destination (row_idx, col_idx);
	} else {
		_subgrid_selector.set_source (row_idx, col_idx);
	}
	redisplay_selection ();
	tracker_editor.main_toolbar.update_interpolate_sensitivity ();
}

void
Grid::setup_init_cursor ()
{
	setup_init_row ();
	setup_init_col ();
}

void
Grid::setup_init_row ()
{
	// Set initial row as first row as that is what the user likely expects
	set_current_row (0, true);
}

void
Grid::setup_init_col ()
{
	TreeViewColumn* col = first_defined_col ();
	if (col) {
		set_current_col (col);
	}

	// TODO: If no current col is defined and a column is created,
	// automatically jump to it.
}

void
Grid::vertical_move (TreeModel::Path& path, const TreeViewColumn* col, int steps, bool wrap, bool jump)
{
	// Defensive: cursor.path used to be able to become empty after clicking
	// below the last row, and the callers copy it here (see
	// set_current_row()).
	if (path.empty ()) {
		return;
	}

	TreeModel::Path init_path = path;
	TreeModel::Path last_def_path = path;
	int init_steps = steps;

	// Move up
	while ((jump && init_steps < 0) || steps < 0) {
		--path[0];

		// Wrap
		if (path[0] < 0) {
			if (wrap) {
				path[0] += pattern.global_nrows;
			} else {
				break;
			}
		}

		// Move
		if (!col || is_cell_defined (path, col)) {
			last_def_path = path;
			if (jump && !is_cell_blank (path, col)) {
				steps = 0;
				break;
			}
			steps++;
		}

		// Avoid infinite loops
		if (path == init_path) {
			break;
		}
	}

	// Move down
	while ((jump && 0 < init_steps) || 0 < steps) {
		++path[0];

		// Wrap
		if (pattern.global_nrows <= path[0]) {
			if (wrap) {
				path[0] -= pattern.global_nrows;
			} else {
				break;
			}
		}

		// Move
		if (!col || is_cell_defined (path, col)) {
			last_def_path = path;
			if (jump && !is_cell_blank (path, col)) {
				steps = 0;
				break;
			}
			steps--;
		}

		// Avoid infinite loops
		if (path == init_path) {
			break;
		}
	}

	// Set final path
	path = last_def_path;

	// If jump has failed rerun once more without jump
	if (jump && (path == init_path || is_cell_blank (path, col))) {
		path = init_path;
		return vertical_move (path, col, init_steps, wrap, false);
	}
}

// TODO: support jump, maybe
void
Grid::horizontal_move (int& colnum, const Gtk::TreeModel::Path& path, int steps, bool group, bool track, bool jump)
{
	// Keep track of the init column type to support tab and detect infinite loops
	TreeViewColumn* init_col = to_col (colnum);
	int pre_mti = to_mti (init_col);
	int pre_cgi = to_cgi (init_col);
	TrackerColumn::NoteType pre_note_type = get_note_type (init_col);
	TrackerColumn::AutomationType pre_automation_type = get_automation_type (init_col);

	const int n_col = get_columns ().size ();
	TreeViewColumn* col;

	// Move to left
	while (steps < 0) {
		--colnum;
		if (colnum < 1) {
			colnum = n_col - 1;
		}
		col = to_col (colnum);
		if (col->get_visible () && is_editable (col) && is_cell_defined (path, col)) {
			if (group) {
				int col_cgi = to_cgi (col);
				int col_mti = to_mti (col);
				TrackerColumn::NoteType col_note_type = get_note_type (col);
				TrackerColumn::AutomationType col_automation_type = get_automation_type (col);
				if (pre_cgi != col_cgi && pre_note_type == col_note_type && pre_automation_type == col_automation_type && pre_mti == col_mti) {
					pre_cgi = col_cgi;
					++steps;
				}
			} else if (track) {
				int col_mti = to_mti (col);
				if (pre_mti != col_mti) {
					pre_mti = col_mti;
					++steps;
				}
			} else {
				++steps;
			}
		}
		// Exit the infinite loop
		if (init_col == col) {
			break;
		}
	}

	// Move to right
	while (0 < steps) {
		++colnum;
		if (n_col <= colnum) {
			colnum = 1;         // colnum 0 is time
		}
		col = to_col (colnum);
		if (col->get_visible () && is_editable (col) && is_cell_defined (path, col)) {
			if (group) {
				int col_cgi = to_cgi (col);
				int col_mti = to_mti (col);
				TrackerColumn::NoteType col_note_type = get_note_type (col);
				TrackerColumn::AutomationType col_automation_type = get_automation_type (col);
				if (pre_cgi != col_cgi && pre_note_type == col_note_type && pre_automation_type == col_automation_type && pre_mti == col_mti) {
					pre_cgi = col_cgi;
					--steps;
				}
			} else if (track) {
				int col_mti = to_mti (col);
				if (pre_mti != col_mti) {
					pre_mti = col_mti;
					--steps;
				}
			} else {
				--steps;
			}
		}
		// Exit the infinite loop
		if (init_col == col) {
			break;
		}
	}
}

void
Grid::vertical_move_current_cursor (int steps, bool wrap, bool jump, bool set_playhead)
{
	TreeModel::Path path = cursor.path;
	TreeViewColumn* col = to_col (cursor.col_idx);
	vertical_move (path, col, steps, wrap, jump);
	set_current_cursor (path, col, set_playhead);
}

void
Grid::vertical_move_current_cursor_default_steps (bool wrap, bool jump, bool set_playhead)
{
	int steps = tracker_editor.main_toolbar.steps_spinner.get_value_as_int ();
	vertical_move_current_cursor (steps, wrap, jump, set_playhead);
}

void
Grid::vertical_move_current_row (int steps, bool wrap, bool jump, bool set_playhead)
{
	TreeModel::Path path = cursor.path;
	vertical_move (path, 0, steps, wrap, jump);
	set_current_row (path, set_playhead);
}

void
Grid::horizontal_move_current_cursor (int steps, bool group, bool track)
{
	int colnum = cursor.col_idx;
	TreeModel::Path path = cursor.path;
	horizontal_move (colnum, cursor.path, steps, group, track);
	TreeViewColumn* col = to_col (colnum);
	set_current_cursor (path, col);

	// Only horizontal cursor movement should follow the cursor horizontally.
	scroll_to_current_col ();
}

bool
Grid::move_current_cursor_key_press (GdkEventKey* ev)
{
	bool ret = false;

	if (is_current_cursor_defined ()) {
		switch (ev->keyval) {
		case GDK_Up:
		case GDK_uparrow:
			vertical_move_current_cursor (-1, wrap(), jump());
			ret = true;
			break;
		case GDK_Down:
		case GDK_downarrow:
			vertical_move_current_cursor (1, wrap(), jump());
			ret = true;
			break;
		case GDK_Left:
		case GDK_leftarrow:
			horizontal_move_current_cursor (-1);
			ret = true;
			break;
		case GDK_Right:
		case GDK_rightarrow:
			horizontal_move_current_cursor (1);
			ret = true;
			break;
		case GDK_Tab:
		{
			// TODO: unfortunately Shift-Tab makes the focus go away
			bool is_shift = ev->state & GDK_SHIFT_MASK;
			bool group = false;
			bool track = true;
			horizontal_move_current_cursor (is_shift ? -1 : 1, group, track);
			ret = true;
			break;
		}
		case GDK_Page_Up:
			vertical_move_current_cursor (-16, false);
			ret = true;
			break;
		case GDK_Page_Down:
			vertical_move_current_cursor (16, false);
			ret = true;
			break;
		case GDK_Home:
			vertical_move_current_cursor (-pattern.global_nrows, false);
			ret = true;
			break;
		case GDK_End:
			vertical_move_current_cursor (pattern.global_nrows, false);
			ret = true;
			break;
		}
	} else {                     // No current cursor
		switch (ev->keyval) {
		case GDK_Up:
		case GDK_uparrow:
			vertical_move_current_row (-1, wrap());
			ret = true;
			break;
		case GDK_Down:
		case GDK_downarrow:
			vertical_move_current_row (1, wrap());
			ret = true;
			break;
		case GDK_Left:
		case GDK_leftarrow:
		case GDK_Right:
		case GDK_rightarrow:
		case GDK_Tab:
			ret = true;
			break;
		case GDK_Page_Up:
			vertical_move_current_row (-16, false);
			ret = true;
			break;
		case GDK_Page_Down:
			vertical_move_current_row (16, false);
			ret = true;
			break;
		case GDK_Home:
			vertical_move_current_row (-pattern.global_nrows, false);
			ret = true;
			break;
		case GDK_End:
			vertical_move_current_row (pattern.global_nrows, false);
			ret = true;
			break;
		}
		if (is_cell_defined (cursor.path, cursor.column))
			set_current_col (cursor.column);
	}

	return ret;
}
