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
Grid::unset_underline_current_step_edit_cell ()
{
	// remove_unused_rows() invalidates cursor.row_idx when it erases the
	// cached row.  Bail out rather than dereferencing the stale cursor.row.
	if (cursor.row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	// The cursor may have been moved to a row where the current cell is
	// undefined: follow_playhead() and time-column clicks call
	// set_current_row() without going through set_current_cursor() when the
	// cell is not valid.  Nothing was underlined there, and running the
	// unset code on the empty cell string used to write the blank marker
	// (e.g. "----" for the delay column) into the grid, leaving a trace.
	if (!is_current_cursor_defined ()) {
		return;
	}

	if (cursor.is_note_type) {
		unset_underline_current_step_edit_note_cell ();
	} else {
		unset_underline_current_step_edit_automation_cell ();
	}
}

void
Grid::unset_underline_current_step_edit_note_cell ()
{
	Gtk::TreeModel::Row& row = cursor.row;
	MtiIdx mti = cursor.mti;
	CgiIdx cgi = cursor.cgi;
	switch (cursor.note_type) {
	case TrackerColumn::NoteType::NOTE:
		break;
	case TrackerColumn::NoteType::CHANNEL: {
		std::string val_str = row[columns->channel[mti][cgi]];
		if (is_blank (val_str)) {
			// Nothing was underlined, but drop any stale attribute anyway
			row[columns->_channel_attributes[mti][cgi]] = Pango::AttrList ();
			break;
		}
		row[columns->channel[mti][cgi]] = TrackerUtils::int_unpad (val_str, base ());
		row[columns->_channel_attributes[mti][cgi]] = Pango::AttrList ();
		break;
	}
	case TrackerColumn::NoteType::VELOCITY: {
		std::string val_str = row[columns->velocity[mti][cgi]];
		if (is_blank (val_str)) {
			// Nothing was underlined, but drop any stale attribute anyway
			row[columns->_velocity_attributes[mti][cgi]] = Pango::AttrList ();
			break;
		}
		row[columns->velocity[mti][cgi]] = TrackerUtils::int_unpad (val_str, base ());
		row[columns->_velocity_attributes[mti][cgi]] = Pango::AttrList ();
		break;
	}
	case TrackerColumn::NoteType::DELAY: {
		std::string val_str = row[columns->delay[mti][cgi]];
		if (is_blank (val_str)) {
			// For some unknown reason the attributes must be reset
			row[columns->_delay_attributes[mti][cgi]] = Pango::AttrList ();
			break;
		}
		bool is_null = TrackerUtils::string_to_num<int> (val_str, base ()) == 0;
		row[columns->delay[mti][cgi]] = is_null ? mk_delay_blank () : TrackerUtils::int_unpad (val_str, base ());
		row[columns->_delay_attributes[mti][cgi]] = Pango::AttrList ();
		break;
	}
	default:
		std::cerr << "Grid::redisplay_current_note_cursor: Implementation Error!" << std::endl;
	}
}

void
Grid::unset_underline_current_step_edit_automation_cell ()
{
	Gtk::TreeModel::Row& row = cursor.row;
	MtiIdx mti = cursor.mti;
	CgiIdx cgi = cursor.cgi;
	switch (cursor.automation_type) {
	case TrackerColumn::AutomationType::AUTOMATION: {
		std::string val_str = row[columns->automation[mti][cgi]];
		if (is_blank (val_str)) {
			break;
		}
		row[columns->automation[mti][cgi]] = TrackerUtils::float_unpad (val_str, base (), precision ());
		row[columns->_automation_attributes[mti][cgi]] = Pango::AttrList ();
		break;
	}
	case TrackerColumn::AutomationType::AUTOMATION_DELAY: {
		std::string val_str = row[columns->automation_delay[mti][cgi]];
		if (is_blank (val_str)) {
			break;
		}
		bool is_null = TrackerUtils::string_to_num<int> (val_str, base ()) == 0;
		row[columns->automation_delay[mti][cgi]] = is_null ? mk_delay_blank () : TrackerUtils::int_unpad (val_str, base ());
		row[columns->_automation_delay_attributes[mti][cgi]] = Pango::AttrList ();
		break;
	}
	default:
		std::cerr << "Grid::redisplay_current_automation_cursor: Implementation Error!" << std::endl;
	}
}

void
Grid::set_underline_current_step_edit_cell ()
{
	// Only cells that exist can carry the step-edit underline.  In particular
	// cursor.row/cursor.column can point to an undefined cell after
	// follow_playhead() has moved the cursor over an inter-region gap.
	if (!is_current_cursor_defined ()) {
		return;
	}

	if (step_edit()) {
		if (cursor.is_note_type) {
			set_underline_current_step_edit_note_cell ();
		} else {
			set_underline_current_step_edit_automation_cell ();
		}
	}
}

void
Grid::set_underline_current_step_edit_note_cell ()
{
	Gtk::TreeModel::Row& row = cursor.row;
	RowIdx row_idx = cursor.row_idx;
	MtiIdx mti = cursor.mti;
	CgiIdx cgi = cursor.cgi;
	switch (cursor.note_type) {
	case TrackerColumn::NoteType::NOTE:
		break;
	case TrackerColumn::NoteType::CHANNEL: {
		std::string val_str = row[columns->channel[mti][cgi]];
		if (is_blank (val_str)) {
			break;
		}
		set_current_pos (0, 1);
		std::pair<std::string, Pango::AttrList> ul = underlined_value (val_str);
		row[columns->channel[mti][cgi]] = ul.first;
		row[columns->_channel_attributes[mti][cgi]] = ul.second;
		break;
	}
	case TrackerColumn::NoteType::VELOCITY: {
		std::string val_str = row[columns->velocity[mti][cgi]];
		if (is_blank (val_str)) {
			break;
		}
		set_current_pos (0, 2);
		std::pair<std::string, Pango::AttrList> ul = underlined_value (val_str);
		row[columns->velocity[mti][cgi]] = ul.first;
		row[columns->_velocity_attributes[mti][cgi]] = ul.second;
		break;
	}
	case TrackerColumn::NoteType::DELAY: {
		std::string val_str = row[columns->delay[mti][cgi]];
		NotePtr note = get_note (row_idx, mti, cgi);
		if (!note) {
			break;
		}
		if (is_blank (val_str)) {
			val_str = "0";
		}
		set_current_pos (0, 3);
		std::pair<std::string, Pango::AttrList> ul = underlined_value (val_str);
		row[columns->delay[mti][cgi]] = ul.first;
		row[columns->_delay_attributes[mti][cgi]] = ul.second;
		break;
	}
	default:
		std::cerr << "Grid::redisplay_current_note_cursor: Implementation Error!" << std::endl;
	}
}

void
Grid::set_underline_current_step_edit_automation_cell ()
{
	Gtk::TreeModel::Row& row = cursor.row;
	RowIdx row_idx = cursor.row_idx;
	MtiIdx mti = cursor.mti;
	MriIdx mri = cursor.mri;
	CgiIdx cgi = cursor.cgi;
	switch (cursor.automation_type) {
	case TrackerColumn::AutomationType::AUTOMATION: {
		std::string val_str = row[columns->automation[mti][cgi]];
		if (is_blank (val_str)) {
			break;
		}
		IDParameter id_param = get_id_param (mti, cgi);
		double l = lower (cursor.row_idx, mti, id_param);
		double u = upper (cursor.row_idx, mti, id_param);
		double mlu = std::max (std::abs (l), std::abs (u));
		int min_pos = is_int_param (cursor.mti, cursor.mri, id_param) ? 0 : MainToolbar::min_position;
		int max_pos = std::floor (std::log10 (mlu));
		set_current_pos (min_pos, max_pos);
		std::pair<std::string, Pango::AttrList> ul = underlined_value (val_str);
		row[columns->automation[mti][cgi]] = ul.first;
		row[columns->_automation_attributes[mti][cgi]] = ul.second;
		break;
	}
	case TrackerColumn::AutomationType::AUTOMATION_DELAY: {
		std::string val_str = row[columns->automation_delay[mti][cgi]];
		if (!has_automation_delay (row_idx, mti, mri, cgi)) {
			break;
		}
		if (is_blank (val_str)) {
			val_str = "0";
		}
		set_current_pos (0, 3);
		std::pair<std::string, Pango::AttrList> ul = underlined_value (val_str);
		row[columns->automation_delay[mti][cgi]] = ul.first;
		row[columns->_automation_delay_attributes[mti][cgi]] = ul.second;
		break;
	}
	default:
		std::cerr << "Grid::redisplay_current_automation_cursor: Implementation Error!" << std::endl;
	}
}

void
Grid::select_current_track ()
{
	if (!cursor.current_tp) {
		return;
	}

	TimeAxisView* tav = tracker_editor.public_editor.time_axis_view_from_stripable (cursor.current_tp->track);
	if (!tav) {
		// The track may belong to a session that is no longer displayed.
		return;
	}
	tracker_editor.public_editor.get_selection ().set (tav);
}

void
Grid::set_step_editing_current_track ()
{
	_note_tracker.reset ();
	if (step_edit() && cursor.current_tp && cursor.current_tp->is_midi_track_pattern ()) {
		cursor.current_tp->midi_track ()->set_step_editing (true, false);
	}
}

void
Grid::unset_step_editing_current_track ()
{
	_note_tracker.reset ();
	if (cursor.current_tp && cursor.current_tp->is_midi_track_pattern ()) {
		cursor.current_tp->midi_track ()->set_step_editing (false, false);
	}
}

void
Grid::unset_step_editing_previous_track ()
{
	_note_tracker.reset ();
	if (cursor.previous_tp && cursor.previous_tp->is_midi_track_pattern ()) {
		cursor.previous_tp->midi_track ()->set_step_editing (false, false);
	}
}

int
Grid::digit_key_press (GdkEventKey* ev)
{
	switch (ev->keyval) {
	// Num keys
	case GDK_0:
	case GDK_parenright:
		return 0;
	case GDK_1:
	case GDK_exclam:
		return 1;
	case GDK_2:
	case GDK_at:
		return 2;
	case GDK_3:
	case GDK_numbersign:
		return 3;
	case GDK_4:
	case GDK_dollar:
		return 4;
	case GDK_5:
	case GDK_percent:
		return 5;
	case GDK_6:
	case GDK_caret:
		return 6;
	case GDK_7:
	case GDK_ampersand:
		return 7;
	case GDK_8:
	case GDK_asterisk:
		return 8;
	case GDK_9:
	case GDK_parenleft:
		return 9;
	case GDK_a:
	case GDK_A:
		return is_hex () ? 10 : -1;
	case GDK_b:
	case GDK_B:
		return is_hex () ? 11 : -1;
	case GDK_c:
	case GDK_C:
		return is_hex () ? 12 : -1;
	case GDK_d:
	case GDK_D:
		return is_hex () ? 13 : -1;
	case GDK_e:
	case GDK_E:
		return is_hex () ? 14 : -1;
	case GDK_f:
	case GDK_F:
		return is_hex () ? 15 : -1;
	default:
		return -1;
	}
}

uint8_t
Grid::pitch_key (GdkEventKey* ev)
{
	char const* key = PianoKeyBindings::get_keycode (ev);
	int relative_pitch = _keyboard_layout.key_binding (key);
	if (relative_pitch < 0 || 127 < relative_pitch)
		return -1;
	int octave = tracker_editor.main_toolbar.octave_spinner.get_value_as_int ();
	uint8_t absolute_pitch = TrackerUtils::pitch ((uint8_t)relative_pitch, octave);
	return 127 < absolute_pitch ? -1 : absolute_pitch;
}

bool
Grid::step_editing_check_midi_event ()
{
	// Make sure some current cursor is defined
	if (!is_current_cursor_defined ())
		return true;

	// Step editing only applies to MIDI tracks.  The cursor may well sit on an
	// audio track (its automation columns are editable cells too), and such a
	// pattern has no MIDI track at all, so midi_track () returns a null
	// pointer: dereferencing it used to fault at a small offset address.
	if (!cursor.current_tp || !cursor.current_tp->is_midi_track_pattern ()) {
		return true;
	}

	ARDOUR::MidiRingBuffer<samplepos_t>& incoming (cursor.current_tp->midi_track ()->step_edit_ring_buffer());
	uint8_t* buf;
	uint32_t bufsize = 32;       // Only 32???

	buf = new uint8_t[bufsize];

	while (incoming.read_space()) {
		samplepos_t time;
		Evoral::EventType type;
		uint32_t size;

		if (!incoming.read_prefix (&time, &type, &size)) {
			break;
		}

		if (size > bufsize) {
			delete [] buf;
			bufsize = size;
			buf = new uint8_t[bufsize];
		}

		if (!incoming.read_contents (size, buf)) {
			break;
		}

		if ((buf[0] & 0xf0) == MIDI_CMD_NOTE_OFF && size == 3) {
			uint8_t pitch = buf[1];
			_note_tracker.remove (pitch, buf[0] & 0xf);
			if (chord_mode() && _note_tracker.empty()) {
				vertical_move_current_cursor_default_steps (wrap(), jump());
			}
		}
		else if ((buf[0] & 0xf0) == MIDI_CMD_NOTE_ON && size == 3) {
			uint8_t pitch = buf[1];
			uint8_t ch = buf[0] & 0xf;
			uint8_t vel = buf[2];
			if (cursor.note_type != TrackerColumn::NoteType::NOTE) {
				_note_tracker.add (pitch, ch, vel);
			}
			switch (cursor.note_type) {
			case TrackerColumn::NoteType::NOTE:
				if (tracker_editor.main_toolbar.overwrite_default ()) {
					step_editing_set_on_note (pitch, ch, vel, false);
				} else {
					step_editing_set_on_note (pitch, false);
				}
				break;
			case TrackerColumn::NoteType::CHANNEL:
				if (tracker_editor.main_toolbar.overwrite_default ()
				    && tracker_editor.main_toolbar.overwrite_existing ()) {
					step_editing_set_note_channel (ch);
				}
				break;
			case TrackerColumn::NoteType::VELOCITY:
				if (tracker_editor.main_toolbar.overwrite_default ()
				    && tracker_editor.main_toolbar.overwrite_existing ()) {
					step_editing_set_note_velocity (vel);
				}
				break;
			case TrackerColumn::NoteType::DELAY:
				break;
			default:
				std::cerr << "Grid::step_editing_check_midi_event: Implementation Error!" << std::endl;
			}
		}
	}
	delete [] buf;

	return true; // do it again, till we stop
}

bool
Grid::step_editing_key_press (GdkEventKey* ev)
{
	bool ret = false;

	switch (cursor.automation_type) {
	case TrackerColumn::AutomationType::AUTOMATION_SEPARATOR:
		switch (cursor.note_type) {
		case TrackerColumn::NoteType::NOTE:
			ret = step_editing_note_key_press (ev);
			break;
		case TrackerColumn::NoteType::CHANNEL:
			ret = step_editing_note_channel_key_press (ev);
			break;
		case TrackerColumn::NoteType::VELOCITY:
			ret = step_editing_note_velocity_key_press (ev);
			break;
		case TrackerColumn::NoteType::DELAY:
			ret = step_editing_note_delay_key_press (ev);
			break;
		default:
			std::cerr << "Grid::key_press: Implementation Error!" << std::endl;
		}
		break;
	case TrackerColumn::AutomationType::AUTOMATION:
		ret = step_editing_automation_key_press (ev);
		break;
	case TrackerColumn::AutomationType::AUTOMATION_DELAY:
		ret = step_editing_automation_delay_key_press (ev);
		break;
	default:
		std::cerr << "Grid::key_press: Implementation Error!" << std::endl;
	}

	return ret;
}

bool
Grid::step_editing_note_key_press (GdkEventKey* ev)
{
	bool ret = false;

	switch (ev->keyval) {

	// Off note
	case GDK_equal:
	case GDK_plus:
	case GDK_Caps_Lock:
		ret = step_editing_set_off_note ();
		break;

	// Delete note
	case GDK_BackSpace:
	case GDK_Delete:
		ret = step_editing_delete_note ();
		break;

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

	default: {
		// On notes
		uint8_t pitch = pitch_key (ev);
		if (is_current_cursor_defined () && pitch < 128) {
			if (!chord_mode() || last_keyval != ev->keyval) { // Avoid key repeat in chord mode
				ret = step_editing_set_on_note (pitch);
			} else {
				ret = true;
			}
		}
		break;
	}
	}

	return ret;
}

bool
Grid::step_editing_set_on_note (uint8_t pitch, bool play)
{
	std::pair<uint8_t, uint8_t> ch_vel = set_on_note (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi, pitch);
	_note_tracker.add (pitch, ch_vel.first, ch_vel.second);

	// In chord mode, move the cursor to the right to form a chord and differ
	// vertical move once the notes have been released.
	if (chord_mode()) {
		horizontal_move_current_cursor (1, true);
	} else {
		vertical_move_current_cursor_default_steps (wrap(), jump());
	}

	if (play) {
		play_note (cursor.mti, pitch, ch_vel.first, ch_vel.second);
	}
	return true;
}

bool
Grid::step_editing_set_on_note (uint8_t pitch, uint8_t ch, uint8_t vel, bool play)
{
	std::pair<uint8_t, uint8_t> ch_vel = set_on_note (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi, pitch, ch, vel);
	_note_tracker.add (pitch, ch_vel.first, ch_vel.second);

	// In chord mode, move the cursor to the right to form a chord and differ
	// vertical move once the notes have been released.
	if (chord_mode()) {
		horizontal_move_current_cursor (1, true);
	} else {
		vertical_move_current_cursor_default_steps (wrap(), jump());
	}

	if (play)
		play_note (cursor.mti, pitch, ch_vel.first, ch_vel.second);
	return true;
}

bool
Grid::step_editing_set_off_note ()
{
	set_off_note (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi);
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_delete_note ()
{
	delete_note (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi);
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_typed_key_press (GdkEventKey* ev, StepDigitFn set_digit, bool allow_sign, StepVoidFn delete_fn)
{
	switch (ev->keyval) {

	// Num keys
	case GDK_0:
	case GDK_parenright:
	case GDK_1:
	case GDK_exclam:
	case GDK_2:
	case GDK_at:
	case GDK_3:
	case GDK_numbersign:
	case GDK_4:
	case GDK_dollar:
	case GDK_5:
	case GDK_percent:
	case GDK_6:
	case GDK_caret:
	case GDK_7:
	case GDK_ampersand:
	case GDK_8:
	case GDK_asterisk:
	case GDK_9:
	case GDK_parenleft:
	case GDK_a:
	case GDK_A:
	case GDK_b:
	case GDK_B:
	case GDK_c:
	case GDK_C:
	case GDK_d:
	case GDK_D:
	case GDK_e:
	case GDK_E:
	case GDK_f:
	case GDK_F:
		return (this->*set_digit) (digit_key_press (ev));

	// Minus
	case GDK_minus:
	case GDK_underscore:
		if (allow_sign) {
			// Change sign
			return (this->*set_digit) (-1);
		}
		break;

	// Plus
	case GDK_plus:
	case GDK_equal:
		if (allow_sign) {
			return (this->*set_digit) (100);
		}
		break;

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
		return move_current_cursor_key_press (ev);

	// Modifier state is tracked by Gtkmm2ext::Keyboard.  Consume the Shift
	// key itself so it does not fall through to Ardour's bindings.
	case GDK_Shift_L:
	case GDK_Shift_R:
		return true;

	// Delete cell content, if supported for that column
	case GDK_BackSpace:
	case GDK_Delete:
		if (delete_fn) {
			return (this->*delete_fn) ();
		}
		break;

	// Cell edit
	case GDK_Return:
		set_cursor (cursor.path, *to_col (cursor.col_idx), true);
		return true;

	default:
		break;
	}

	return false;
}

bool
Grid::step_editing_note_channel_key_press (GdkEventKey* ev)
{
	return step_editing_typed_key_press (ev, &Grid::step_editing_set_note_channel_digit, false, nullptr);
}

bool
Grid::step_editing_set_note_channel_digit (int digit)
{
	NotePtr note = get_on_note (cursor.row_idx, cursor.mti, cursor.cgi);
	if (note) {
		int ch = note->channel ();
		int new_ch = TrackerUtils::change_digit (ch + (is_hex () ? 0 : 1), digit, cursor.pos, base (), precision ());
		set_note_channel (cursor.mti, cursor.mri, note, new_ch - (is_hex () ? 0 : 1));
	}
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_set_note_channel (uint8_t ch)
{
	NotePtr note = get_on_note (cursor.row_idx, cursor.mti, cursor.cgi);
	if (note) {
		set_note_channel (cursor.mti, cursor.mri, note, ch);
	}
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_note_velocity_key_press (GdkEventKey* ev)
{
	return step_editing_typed_key_press (ev, &Grid::step_editing_set_note_velocity_digit, false, nullptr);
}

bool
Grid::step_editing_set_note_velocity_digit (int digit)
{
	NotePtr note = get_on_note (cursor.row_idx, cursor.mti, cursor.cgi);
	if (note) {
		int vel = note->velocity ();
		int new_vel = TrackerUtils::change_digit (vel, digit, cursor.pos, base (), precision ());
		set_note_velocity (cursor.mti, cursor.mri, note, new_vel);
	}
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_set_note_velocity (uint8_t vel)
{
	NotePtr note = get_on_note (cursor.row_idx, cursor.mti, cursor.cgi);
	if (note) {
		set_note_velocity (cursor.mti, cursor.mri, note, vel);
	}
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_note_delay_key_press (GdkEventKey* ev)
{
	return step_editing_typed_key_press (ev, &Grid::step_editing_set_note_delay, true, &Grid::step_editing_delete_note_delay);
}

bool
Grid::step_editing_set_note_delay (int digit)
{
	NotePtr on_note = get_on_note (cursor.row_idx, cursor.mti, cursor.cgi);
	NotePtr off_note = get_off_note (cursor.row_idx, cursor.mti, cursor.cgi);
	if (on_note || off_note) {
		// Fetch delay
		int old_delay = on_note ? get_on_note_delay (on_note, cursor.row_idx, cursor.mti, cursor.mri)
			: get_off_note_delay (off_note, cursor.row_idx, cursor.mti, cursor.mri);

		// Update delay
		int new_delay = TrackerUtils::change_digit_or_sign (old_delay, digit, cursor.pos, base (), precision ());
		set_note_delay (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi, new_delay);
	}

	// Move the cursor
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_delete_note_delay ()
{
	NotePtr note = get_note (cursor.row_idx, cursor.mti, cursor.cgi);
	if (note) {
		set_note_delay (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi, 0);
	}
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_automation_key_press (GdkEventKey* ev)
{
	return step_editing_typed_key_press (ev, &Grid::step_editing_set_automation_value, true, &Grid::step_editing_delete_automation);
}

bool
Grid::step_editing_set_automation_value (int digit)
{
	std::pair<double, bool> val_def = get_automation_value (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi);
	double oval = val_def.second ? val_def.first : get_automation_interpolation_value (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi);

	// Set new value
	// Round in case it is int automation
	if (is_int_param (cursor.mti, cursor.mri, get_id_param (cursor.mti, cursor.cgi))) {
		oval = std::round (oval);
	}

	double nval = TrackerUtils::change_digit_or_sign (oval, digit, cursor.pos, base (), precision ());

	// TODO: replace by lock, and have redisplay_grid_connect_call immediately
	// return when such lock is taken.
	redisplay_grid_connect_call_enabled = false;
	set_automation_value (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi, nval);

	// Move cursor
	vertical_move_current_cursor_default_steps (wrap(), jump());

	// Redisplay model with the new value
	// TODO: optimize
	redisplay_grid_direct_call (); // NEXT: this shouldn't be necessary
	// TODO: Need to rerun because apparently redisplay_grid overwrite the
	// underlined cell, once optimized avoid such redundancy as well.
	set_underline_current_step_edit_cell ();
	redisplay_grid_connect_call_enabled = true;

	return true;
}

bool
Grid::step_editing_delete_automation ()
{
	// TODO: replace by lock, and have redisplay_grid_connect_call immediately
	// return when such lock is taken.
	redisplay_grid_connect_call_enabled = false;
	delete_automation_value (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi);

	// Move cursor
	vertical_move_current_cursor_default_steps (wrap(), jump());

	// Redisplay model with the new value
	// TODO: optimize
	redisplay_grid_direct_call ();
	// TODO: Need to rerun because apparently redisplay_grid overwrite the
	// underlined cell, once optimized avoid such redundancy as well.
	set_underline_current_step_edit_cell ();
	redisplay_grid_connect_call_enabled = true;

	return true;
}

bool
Grid::step_editing_automation_delay_key_press (GdkEventKey* ev)
{
	return step_editing_typed_key_press (ev, &Grid::step_editing_set_automation_delay, true, &Grid::step_editing_delete_automation_delay);
}

bool
Grid::step_editing_set_automation_delay (int digit)
{
	std::pair<int, bool> val_def = get_automation_delay (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi);
	int old_delay = val_def.first;

	// For some unknown reason, changing the delay does not trigger a
	// redisplay_grid_connect_call. For that reason we directly call it. But
	// before that we have to disable connect calls.
	redisplay_grid_connect_call_enabled = false;

	// Set new value
	if (val_def.second) {
		int new_delay = TrackerUtils::change_digit_or_sign (old_delay, digit, cursor.pos, base (), precision ());
		set_automation_delay (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi, new_delay);
	}

	// Move cursor
	vertical_move_current_cursor_default_steps (wrap(), jump());

	// TODO: this highly inefficient, optimize
	redisplay_grid_direct_call ();
	set_underline_current_step_edit_cell ();
	redisplay_grid_connect_call_enabled = true;

	return true;
}

bool
Grid::step_editing_delete_automation_delay ()
{
	// For some unknown reason, changing the delay does not trigger a
	// redisplay_grid_connect_call. For that reason we directly call it. But
	// before that we have to disable connect calls.
	redisplay_grid_connect_call_enabled = false;
	delete_automation_delay (cursor.row_idx, cursor.mti, cursor.mri, cursor.cgi);

	// Move cursor
	vertical_move_current_cursor_default_steps (wrap(), jump());

	// TODO: this highly inefficient, optimize
	redisplay_grid_direct_call ();
	set_underline_current_step_edit_cell ();
	redisplay_grid_connect_call_enabled = true;

	return true;
}

bool
Grid::step_editing_key_release (GdkEventKey* ev)
{
	// Make sure there is a current track
	if (!cursor.current_tp) {
		return false;
	}

	// Make sure it is a midi track
	if (!cursor.current_tp->is_midi_track_pattern ()) {
		return false;
	}

	// Release a possible on note and move cursor if in chord mode
	uint8_t pitch = pitch_key (ev);
	if (pitch < 128) {
		release_note (cursor.mti, pitch);
		if (cursor.note_type == TrackerColumn::NoteType::NOTE && chord_mode() && _note_tracker.empty()) {
			vertical_move_current_cursor_default_steps (wrap(), jump());
		}

		return true;
	}

	return false;
}
