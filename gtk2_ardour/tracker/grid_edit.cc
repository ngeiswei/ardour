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

ColumnContentType
Grid::column_content_type (const Gtk::TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	if (!tc) {
		return ColumnContentType::EMPTY;
	}

	if (tc->note_type == TrackerColumn::NoteType::NOTE) {
		return ColumnContentType::NOTE;
	}

	if (tc->is_note_type () || tc->is_automation_type ()) {
		return ColumnContentType::VALUE;
	}

	return ColumnContentType::EMPTY;
}

ColumnContentType
Grid::column_content_type (ColIdx col_idx) const
{
	return column_content_type (to_col (col_idx));
}

bool
Grid::is_cell_content_compatible (const Gtk::TreeViewColumn* col, ColumnContentType type) const
{
	return column_content_type_compatible (type, column_content_type (col));
}

bool
Grid::set_cell_content (RowIdx row_idx, ColIdx col_idx, const std::string& text, ColumnContentType type)
{
	if (!is_cell_defined (row_idx, col_idx)) {
		return false;
	}

	Gtk::TreeViewColumn* col = to_col (col_idx);
	if (!is_cell_content_compatible (col, type)) {
		return false;
	}

	Gtk::TreeModel::Path path = to_path (row_idx);
	MtiIdx mti = to_mti (col);
	CgiIdx cgi = to_cgi (col);
	MriIdx mri = to_mri (path, col);

	if (is_note_type (col)) {
		switch (get_note_type (col)) {
		case TrackerColumn::NoteType::NOTE:
			set_note_text(row_idx, mti, mri, cgi, text);
			break;
		case TrackerColumn::NoteType::CHANNEL:
			set_note_channel_text (row_idx, mti, mri, cgi, text);
			break;
		case TrackerColumn::NoteType::VELOCITY:
			set_note_velocity_text (row_idx, mti, mri, cgi, text);
			break;
		case TrackerColumn::NoteType::DELAY:
			set_note_delay_text (row_idx, mti, mri, cgi, text);
			break;
		default:
			std::cerr << "Grid::set_cell_content: Implementation Error!" << std::endl;
			return false;
		}
	} else { // Auto type
		switch (get_automation_type (col)) {
		case TrackerColumn::AutomationType::AUTOMATION:
			set_automation_value_text (row_idx, mti, mri, cgi, text);
			break;
		case TrackerColumn::AutomationType::AUTOMATION_DELAY:
			set_automation_delay_text (row_idx, mti, mri, cgi, text);
			break;
		default:
			std::cerr << "Grid::set_cell_content: Implementation Error!" << std::endl;
			return false;
		}
	}

	return true;
}

// TODO: this somewhat duplicates Grid::redisplay_note_foreground.  Is there a
// way to refactorize that?
std::string
Grid::get_cell_content (RowIdx row_idx, ColIdx col_idx) const
{
	const TreeViewColumn* col = to_col (col_idx);
	Gtk::TreeModel::Path path = to_path (row_idx);
	MtiIdx mti = to_mti (col);
	CgiIdx cgi = to_cgi (col);
	MriIdx mri = to_mri (path, col);

	if (is_note_type (col)) {
		if (!has_note (path, mti, cgi)) {
			return "";
		}

		// Ignore ***
		if (!is_note_displayable (row_idx, mti, mri, cgi)) {
			return "";
		}

		NotePtr on_note = get_on_note (row_idx, mti, cgi);
		NotePtr off_note = get_off_note (row_idx, mti, cgi);
		switch (get_note_type (col)) {
		case TrackerColumn::NoteType::NOTE:
			if (on_note) {
				return ParameterDescriptor::midi_note_name (on_note->note ());
			} else {
				return note_off_str;
			}
			break;
		case TrackerColumn::NoteType::CHANNEL:
			if (on_note) {
				return TrackerUtils::channel_to_string (on_note->channel (), base ());
			} else {
				return "";
			}
			break;
		case TrackerColumn::NoteType::VELOCITY:
			if (on_note) {
				return TrackerUtils::num_to_string ((int)on_note->velocity (), base (), precision ());
			} else {
				return "";
			}
			break;
		case TrackerColumn::NoteType::DELAY: {
			int delay = on_note ? get_on_note_delay (on_note, row_idx, mti, mri)
				: get_off_note_delay (off_note, row_idx, mti, mri);
			if (delay != 0) {
				return TrackerUtils::num_to_string (delay, base (), precision ());
			} else {
				return "";
			}
			break;
		}
		default:
			std::cerr << "Grid::get_cell_content: Implementation Error!" << std::endl;
		}
	} else { // Auto type
		if (!has_automation_value (row_idx, mti, mri, cgi)) {
			return "";
		}

		// For now ignore ***
		if (!is_automation_displayable (row_idx, mti, mri, cgi)) {
			return "";
		}

		switch (get_automation_type (col)) {
		case TrackerColumn::AutomationType::AUTOMATION: {
			double value = get_automation_value (row_idx, mti, mri, cgi).first;
			return TrackerUtils::num_to_string (value, base (), precision ());
			break;
		}
		case TrackerColumn::AutomationType::AUTOMATION_DELAY: {
			int delay = get_automation_delay (row_idx, mti, mri, cgi).first;
			if (delay != 0) {
				return TrackerUtils::num_to_string (delay, base (), precision ());
			} else {
				return "";
			}
			break;
		}
		default:
			std::cerr << "Grid::get_cell_content: Implementation Error!" << std::endl;
		}
	}
	return "";
}

void
Grid::interpolate_selection ()
{
	if (!model) {
		return;
	}

	SubgridSelector& selector = _subgrid_selector;
	if (!selector.has_selection ()) {
		return;
	}

	const int nrows = std::min (pattern.global_nrows, (int)model->children ().size ());
	const RowIdx top_row_idx = selector.top_row_idx;
	const RowIdx bottom_row_idx = selector.bottom_row_idx;
	const int ncols = (int)get_columns ().size ();

	// Interpolation needs two rows: the top and bottom rows define the
	// endpoints, and their selected columns must contain existing values.
	if (top_row_idx < 0 || bottom_row_idx < 0 ||
	    top_row_idx >= bottom_row_idx || bottom_row_idx >= nrows) {
		return;
	}

	const ColIdx left_col_idx = std::max (ColIdx (0), selector.left_col_idx);
	const ColIdx right_col_idx = std::min (ColIdx (ncols - 1), selector.right_col_idx);
	if (right_col_idx < left_col_idx) {
		return;
	}

	{
		BulkEdit bulk (tracker_editor, _("interpolate"));

		for (ColIdx col_idx = left_col_idx; col_idx <= right_col_idx; ++col_idx) {
			if (!is_editable (col_idx) || !is_visible (col_idx)) {
				continue;
			}

			Gtk::TreeViewColumn* col = to_col (col_idx);
			if (!col || column_content_type (col_idx) == ColumnContentType::EMPTY) {
				continue;
			}

			const MtiIdx mti = to_mti (col);
			const CgiIdx cgi = to_cgi (col);
			if (mti < 0 || cgi < 0) {
				continue;
			}

			if (is_note_type (col)) {
				const TrackerColumn::NoteType note_type = get_note_type (col);
				if (note_type == TrackerColumn::NoteType::NOTE ||
				    note_type == TrackerColumn::NoteType::SEPARATOR) {
					continue;
				}

				MriIdx mri_top, mri_bottom;
				NotePtr on_top, off_top, on_bottom, off_bottom;
				double value_top, value_bottom;
				if (!note_interpolation_value (top_row_idx, col, mti, cgi, note_type,
				                               mri_top, on_top, off_top, value_top) ||
				    !note_interpolation_value (bottom_row_idx, col, mti, cgi, note_type,
				                               mri_bottom, on_bottom, off_bottom, value_bottom)) {
					continue;
				}

				struct NoteDelayEdit {
					RowIdx row_idx;
					MriIdx mri;
					NotePtr on_note;
					NotePtr off_note;
					int value;
				};
				std::vector<NoteDelayEdit> delay_edits;

				for (RowIdx row_idx = top_row_idx + 1; row_idx < bottom_row_idx; ++row_idx) {
					MriIdx mri;
					NotePtr on_note, off_note;
					double value;
					if (!note_interpolation_value (row_idx, col, mti, cgi, note_type,
					                               mri, on_note, off_note, value)) {
						continue;
					}

					int int_value;
					if (note_type == TrackerColumn::NoteType::CHANNEL) {
						int_value = TrackerUtils::interpolate_int (value_top, value_bottom,
						                                           top_row_idx, bottom_row_idx, row_idx, 0, 15);
					} else if (note_type == TrackerColumn::NoteType::VELOCITY) {
						int_value = TrackerUtils::interpolate_int (value_top, value_bottom,
						                                           top_row_idx, bottom_row_idx, row_idx, 0, 127);
					} else { // DELAY
						const MidiRegionPattern& mrp = pattern.midi_region_pattern (mti, mri);
						int_value = TrackerUtils::interpolate_int (value_top, value_bottom,
						                                           top_row_idx, bottom_row_idx, row_idx,
						                                           mrp.delay_ticks_min (), mrp.delay_ticks_max ());
					}

					if (note_type == TrackerColumn::NoteType::DELAY) {
						// Structural note edits are applied after collecting all
						// targets, so moving a note cannot invalidate the row lookups
						// for the remaining targets.
						delay_edits.push_back ({row_idx, mri, on_note, off_note, int_value});
					} else {
						set_interpolated_note_value (row_idx, mti, mri, cgi, note_type,
						                             on_note, off_note, int_value);
					}
				}

				for (const NoteDelayEdit& edit : delay_edits) {
					set_interpolated_note_value (edit.row_idx, mti, edit.mri, cgi, note_type,
					                             edit.on_note, edit.off_note, edit.value);
				}

			} else if (is_automation_type (col)) {
				const IDParameter id_param = get_id_param (mti, cgi);
				if (id_param == TrackerUtils::defaultIDParameter ()) {
					continue;
				}

				const TrackerColumn::AutomationType automation_type = get_automation_type (col);

				if (automation_type == TrackerColumn::AutomationType::AUTOMATION) {
					MriIdx mri_top, mri_bottom;
					bool has_event_top, has_event_bottom;
					double value_top, value_bottom;
					if (!automation_interpolation_value (top_row_idx, col, mti, cgi, id_param,
					                                     mri_top, has_event_top, value_top) ||
					    !has_event_top ||
					    !automation_interpolation_value (bottom_row_idx, col, mti, cgi, id_param,
					                                     mri_bottom, has_event_bottom, value_bottom) ||
					    !has_event_bottom) {
						continue;
					}

					for (RowIdx row_idx = top_row_idx + 1; row_idx < bottom_row_idx; ++row_idx) {
						MriIdx mri;
						bool has_event;
						double value;
						if (!automation_interpolation_value (row_idx, col, mti, cgi, id_param,
						                                     mri, has_event, value)) {
							continue;
						}

						double interpolated = TrackerUtils::interpolate (value_top, value_bottom,
						                                                 top_row_idx, bottom_row_idx, row_idx);
						if (is_int_param (mti, mri_top, id_param)) {
							const int lower_bound = (int)std::lround (lower (row_idx, mti, id_param));
							const int upper_bound = (int)std::lround (upper (row_idx, mti, id_param));
							interpolated = TrackerUtils::interpolate_int (value_top, value_bottom,
							                                               top_row_idx, bottom_row_idx, row_idx,
							                                               lower_bound, upper_bound);
						}

						// Create an event on an empty cell at the row position (no
						// delay), or update the existing event's value in place.
						pattern.set_automation_value (interpolated, row_idx, mti, mri, id_param, 0);
					}

				} else if (automation_type == TrackerColumn::AutomationType::AUTOMATION_DELAY) {
					MriIdx mri_top, mri_bottom;
					int delay_top, delay_bottom;
					if (!automation_interpolation_delay (top_row_idx, col, mti, cgi, id_param,
					                                     mri_top, delay_top) ||
					    !automation_interpolation_delay (bottom_row_idx, col, mti, cgi, id_param,
					                                     mri_bottom, delay_bottom)) {
						continue;
					}

					for (RowIdx row_idx = top_row_idx + 1; row_idx < bottom_row_idx; ++row_idx) {
						MriIdx mri;
						int delay;
						if (!automation_interpolation_delay (row_idx, col, mti, cgi, id_param,
						                                     mri, delay)) {
							continue;
						}

						const int interpolated = TrackerUtils::interpolate_int (delay_top, delay_bottom,
						                                                        top_row_idx, bottom_row_idx, row_idx,
						                                                        pattern.tps[mti]->delay_ticks_min (),
						                                                        pattern.tps[mti]->delay_ticks_max ());

						// Delays are attributes of existing events, so never create
						// new automation events here.
						pattern.set_automation_delay (interpolated, row_idx, mti, mri, id_param);
					}
				}
			}
		}
	}

	redisplay_grid_direct_call ();
}

NotePtr
Grid::get_on_note (const std::string& path, MtiIdx mti, CgiIdx cgi) const
{
	return get_on_note (to_path (path), mti, cgi);
}

NotePtr
Grid::get_on_note (const TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const
{
	return get_on_note (to_row_index (path), mti, cgi);
}

NotePtr
Grid::get_on_note (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const
{
	return pattern.on_note (row_idx, mti, pattern.to_mri (row_idx, mti), cgi);
}

NotePtr
Grid::get_off_note (const std::string& path_str, MtiIdx mti, CgiIdx cgi) const
{
	return get_off_note (to_path (path_str), mti, cgi);
}

NotePtr
Grid::get_off_note (const TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const
{
	return get_off_note (to_row_index (path), mti, cgi);
}

NotePtr
Grid::get_off_note (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const
{
	return pattern.off_note (row_idx, mti, pattern.to_mri (row_idx, mti), cgi);
}

int
Grid::get_on_note_delay (NotePtr on_note, RowIdx row_idx, MtiIdx mti, MriIdx mri) const
{
	return pattern.region_relative_delay_ticks (on_note->time (), row_idx, mti, mri);
}

int
Grid::get_off_note_delay (NotePtr off_note, RowIdx row_idx, MtiIdx mti, MriIdx mri) const
{
	return pattern.region_relative_delay_ticks (off_note->end_time (), row_idx, mti, mri);
}

NotePtr
Grid::get_note (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const
{
	return get_note (to_path (row_idx), mti, cgi);
}

NotePtr
Grid::get_note (const std::string& path_str, MtiIdx mti, CgiIdx cgi) const
{
	return get_note (to_path (path_str), mti, cgi);
}

NotePtr
Grid::get_note (const TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const
{
	NotePtr on_note = get_on_note (path, mti, cgi);
	if (on_note) {
		return on_note;
	}
	return get_off_note (path, mti, cgi);
}

bool
Grid::has_note (const TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const
{
	return get_note (path, mti, cgi) != 0;
}

void
Grid::editing_note_started (CellEditable* ed, const std::string& path, MtiIdx mti, CgiIdx cgi)
{
	editing.col = note_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_note_channel_started (CellEditable* ed, const std::string& path, MtiIdx mti, CgiIdx cgi)
{
	editing.col = note_channel_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_note_velocity_started (CellEditable* ed, const std::string& path, MtiIdx mti, CgiIdx cgi)
{
	editing.col = note_velocity_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_note_delay_started (CellEditable* ed, const std::string& path, MtiIdx mti, CgiIdx cgi)
{
	editing.col = note_delay_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_automation_started (CellEditable* ed, const std::string& path, MtiIdx mti, CgiIdx cgi)
{
	editing.col = automation_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_automation_delay_started (CellEditable* ed, const std::string& path, MtiIdx mti, CgiIdx cgi)
{
	editing.col = automation_delay_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_started (CellEditable* ed, const std::string& path, MtiIdx mti, CgiIdx cgi)
{
	editing.path = TreePath (path);
	editing.row_idx = to_row_index (editing.path);
	editing.mti = mti;
	editing.mtp = pattern.tps[editing.mti].get ();
	editing.mri = pattern.to_mri (editing.row_idx, editing.mti);
	editing.cgi = cgi;
	editing.editable = ed;

	// For now set the current cursor to the edit cursor
	cursor.mti = mti;
}

void
Grid::clear_editables ()
{
	editing.path.clear ();
	editing.row_idx = BasePattern::INVALID_ROW;
	editing.col = BasePattern::INVALID_COL;
	editing.mti = -1;
	editing.mtp = 0;
	editing.mri = -1;
	editing.cgi = BasePattern::INVALID_CGI;
	editing.editable = 0;

	redisplay_grid_direct_call ();
}

void
Grid::editing_canceled ()
{
	clear_editables ();
}

uint8_t
Grid::parse_pitch (const std::string& text) const
{
	return TrackerUtils::parse_pitch (text, tracker_editor.main_toolbar.octave_spinner.get_value_as_int ());
}

void
Grid::note_edited (const std::string& path, const std::string& text)
{
	set_note_text (editing.row_idx, editing.mti, editing.mri, editing.cgi, text);
	clear_editables ();
}

void
Grid::set_note_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text)
{
	std::string norm_text = boost::erase_all_copy (text, " ");
	bool is_del = norm_text.empty();
	bool is_off = !is_del && (norm_text[0] == note_off_str[0]);
	uint8_t pitch = parse_pitch (norm_text);
	bool is_on = pitch <= 127;

	if (is_on) {
		set_on_note (row_idx, mti, mri, cgi, pitch);
	} else if (is_off) {
		set_off_note (row_idx, mti, mri, cgi);
	} else if (is_del) {
		delete_note (row_idx, mti, mri, cgi);
	}
}

void
Grid::remove_on_notes_update_cmd (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, MidiModel::NoteDiffCommand* cmd)
{
	RowToNotesRange on_rng = pattern.on_notes_range (row_idx, mti, mri, cgi);
	for (; on_rng.first != on_rng.second; ++on_rng.first) {
		cmd->remove (on_rng.first->second);
	}
}

NotePtr
Grid::add_new_note (MtiIdx mti, MriIdx mri, CgiIdx cgi, Temporal::Beats start, Temporal::Beats length,
                    uint8_t pitch, uint8_t ch, uint8_t vel, MidiModel::NoteDiffCommand* cmd)
{
	NotePtr new_note (new NoteType (ch, start, length, pitch, vel));
	cmd->add (new_note);
	// Pre-emptively add the note in mnp so that it knows in which track it is
	// supposed to be.
	pattern.midi_notes_pattern (mti, mri).add (cgi, new_note);
	return new_note;
}

std::pair<uint8_t, uint8_t>
Grid::set_on_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, uint8_t pitch)
{
	uint8_t channel = tracker_editor.main_toolbar.channel_spinner.get_value_as_int () - 1;
	uint8_t velocity = tracker_editor.main_toolbar.velocity_spinner.get_value_as_int ();
	return set_on_note (row_idx, mti, mri, cgi, pitch, channel, velocity);
}

std::pair<uint8_t, uint8_t>
Grid::set_on_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, uint8_t pitch, uint8_t ch, uint8_t vel)
{
	// Ignore *** if configured as such
	if (skip_note_stars (row_idx, mti, mri, cgi)) {
		return std::make_pair(ch, vel);
	}

	uint8_t new_ch = ch;
	uint8_t new_vel = vel;

	// Abort if the new pitch is invalid
	if (127 < pitch) {
		return std::make_pair(0, 0);
	}

	NotePtr on_note = get_on_note (row_idx, mti, cgi);
	NotePtr off_note = get_off_note (row_idx, mti, cgi);

	int delay = tracker_editor.main_toolbar.delay_spinner.get_value_as_int ();

	MidiModel::NoteDiffCommand* cmd = nullptr;

	if (!is_note_displayable (row_idx, mti, mri, cgi)) {
		// Overwrite a *** cell: drop the on note(s) hidden behind the stars and
		// insert the new note instead.  If a previous note ends on this cell,
		// resize it so that it ends exactly where the new note starts (a no-op
		// when the new delay matches its current end).
		cmd = pattern.midi_model (mti, mri)->new_note_diff_command (_("overwrite note"));

		remove_on_notes_update_cmd (row_idx, mti, mri, cgi, cmd);

		Temporal::Beats here = pattern.region_relative_beats (row_idx, mti, mri, delay);

		if (off_note && off_note->time () < here) {
			Temporal::Beats new_length = here - off_note->time ();
			cmd->change (off_note, MidiModel::NoteDiffCommand::Length, new_length);
		}

		Temporal::Beats end = pattern.next_on_note_beats (row_idx, mti, mri, cgi);
		Temporal::Beats length = end - here;
		add_new_note (mti, mri, cgi, here, length, pitch, ch, vel, cmd);
	} else if (on_note) {
		// Change the pitch of the on note
		char const * opname = _("change note");
		// TODO: move the following outside of Grid.  Maybe within Pattern or
		// such.  That way the ardour/midi_model.h include can be removed.
		cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
		cmd->change (on_note, MidiModel::NoteDiffCommand::NoteNumber, pitch);
		if (tracker_editor.main_toolbar.overwrite_existing ()) {
			cmd->change (on_note, MidiModel::NoteDiffCommand::Channel, ch);
			cmd->change (on_note, MidiModel::NoteDiffCommand::Velocity, vel);
			set_note_delay_update_cmd (on_note, off_note, row_idx, mti, mri, delay, cmd);
		} else {
			new_ch = on_note->channel ();
			new_vel = on_note->velocity ();
		}
	} else if (off_note) {
		// Replace off note by another (non-off) note. Calculate the start
		// time and length of the new on note.
		Temporal::Beats start = off_note->end_time ();
		Temporal::Beats end = pattern.next_on_note_beats (row_idx, mti, mri, cgi);
		Temporal::Beats length = end - start;
		// Build note using defaults
		char const * opname = _("add note");
		cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
		NotePtr new_note = add_new_note (mti, mri, cgi, start, length, pitch, ch, vel, cmd);
		if (tracker_editor.main_toolbar.overwrite_existing ()) {
			set_note_delay_update_cmd (new_note, off_note, row_idx, mti, mri, delay, cmd);
		}
	} else {
		// Create a new on note in an empty cell
		// Fetch useful information for most cases
		Temporal::Beats here = pattern.region_relative_beats (row_idx, mti, mri, delay);
		NotePtr prev_note = pattern.find_prev_on_note (row_idx, mti, mri, cgi);
		Temporal::Beats prev_start;
		Temporal::Beats prev_end;
		if (prev_note) {
			prev_start = prev_note->time ();
			prev_end = prev_note->end_time ();
		}

		char const * opname = _("add note");
		cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
		// Only update the length the previous note if the new on note
		// is shortening it.
		if (prev_note) {
			if (here <= prev_end) {
				Temporal::Beats new_length = here - prev_start;
				cmd->change (prev_note, MidiModel::NoteDiffCommand::Length, new_length);
			}
		}

		// Create the new note using the defaults. Calculate the start
		// and length of the new note
		Temporal::Beats end = pattern.next_on_note_beats (row_idx, mti, mri, cgi);
		// If new note occur between the on note and off note of the previous
		// note, then use the off note of the previous note as off note of the
		// new note.
		if (prev_note && here < prev_end && prev_end < end)
			end = prev_end;
		Temporal::Beats length = end - here;
		add_new_note (mti, mri, cgi, here, length, pitch, ch, vel, cmd);
	}

	// Apply note changes
	apply_command (mti, mri, cmd);

	return std::make_pair(new_ch, new_vel);
}

void
Grid::set_off_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi)
{
	// Ignore *** if configured as such
	if (skip_note_stars (row_idx, mti, mri, cgi)) {
		return;
	}

	NotePtr on_note = get_on_note (row_idx, mti, cgi);
	NotePtr off_note = get_off_note (row_idx, mti, cgi);

	MidiModel::NoteDiffCommand* cmd = nullptr;

	if (!is_note_displayable (row_idx, mti, mri, cgi)) {
		// Overwrite a *** cell: drop its on note(s), then place the off event,
		// resizing the previous note so that it ends where the off is placed.
		cmd = pattern.midi_model (mti, mri)->new_note_diff_command (_("overwrite note"));

		remove_on_notes_update_cmd (row_idx, mti, mri, cgi, cmd);

		int delay = (off_note and !tracker_editor.main_toolbar.overwrite_existing ()) ?
			get_off_note_delay (off_note, row_idx, mti, mri)
			: tracker_editor.main_toolbar.delay_spinner.get_value_as_int ();

		Temporal::Beats here = pattern.region_relative_beats (row_idx, mti, mri, delay);
		NotePtr prev_note = pattern.find_prev_on_note (row_idx, mti, mri, cgi);
		if (prev_note && prev_note->time () < here) {
			Temporal::Beats new_length = here - prev_note->time ();
			cmd->change (prev_note, MidiModel::NoteDiffCommand::Length, new_length);
		}
	} else if (on_note) {
		// Replace the on note by an off note, that is remove the on note
		char const * opname = _("delete note");
		cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
		cmd->remove (on_note);

		// If there is no off note, update the length of the preceding node
		// to match the new off note (smart off note).
		if (!off_note) {
			NotePtr prev_note = pattern.find_prev_on_note (row_idx, mti, mri, cgi);
			if (prev_note) {
				Temporal::Beats length = on_note->time () - prev_note->time ();
				cmd->change (prev_note, MidiModel::NoteDiffCommand::Length, length);
			}
		}
	} else {
		// Create a new off note in an empty cell or update existing off note
		int delay = (off_note and !tracker_editor.main_toolbar.overwrite_existing ()) ?
			get_off_note_delay (off_note, row_idx, mti, mri)
			: tracker_editor.main_toolbar.delay_spinner.get_value_as_int ();

		// Fetch useful information for most cases
		Temporal::Beats here = pattern.region_relative_beats (row_idx, mti, mri, delay);
		NotePtr prev_note = pattern.find_prev_on_note (row_idx, mti, mri, cgi);
		Temporal::Beats prev_start;
		Temporal::Beats prev_end;
		if (prev_note) {
			prev_start = prev_note->time ();
			prev_end = prev_note->end_time ();
		}

		// Update the length the previous note to match the new off
		// note no matter what (smart off note).
		if (prev_note) {
			Temporal::Beats new_length = here - prev_start;
			char const * opname = _("resize note");
			cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
			cmd->change (prev_note, MidiModel::NoteDiffCommand::Length, new_length);
		}
	}

	// Apply note changes
	apply_command (mti, mri, cmd);
}

void
Grid::delete_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi)
{
	// Ignore *** if configured as such
	if (skip_note_stars (row_idx, mti, mri, cgi)) {
		return;
	}

	MidiModel::NoteDiffCommand* cmd = nullptr;
	char const * opname = _("delete note");
	cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);

	// Remove all on notes
	remove_on_notes_update_cmd (row_idx, mti, mri, cgi, cmd);

	// Change duration of off note if necessary
	NotePtr off_note = get_off_note (row_idx, mti, cgi);
	if (off_note) {
		NotePtr prev_note = pattern.find_prev_on_note (row_idx, mti, mri, cgi);
		if (prev_note && (prev_note == off_note)) {
			// Calculate the length of the previous note and update it to end at
			// the next note
			Temporal::Beats start = prev_note->time ();
			Temporal::Beats on_end = pattern.next_on_note_beats (row_idx, mti, mri, cgi);
			Temporal::Beats off_end = pattern.next_off_note_beats (row_idx, mti, mri, cgi);
			Temporal::Beats end = on_end < off_end ? on_end : off_end;
			Temporal::Beats length = end - start;
			cmd->change (prev_note, MidiModel::NoteDiffCommand::Length, length);
		}
	}

	// Apply note changes
	apply_command (mti, mri, cmd);
}

void
Grid::note_channel_edited (const std::string& path, const std::string& text)
{
	set_note_channel_text (editing.row_idx, editing.mti, editing.mri, editing.cgi, text);
	clear_editables ();
}

void
Grid::set_note_channel_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text)
{
	// Ignore ***
	if (!is_note_displayable (row_idx, mti, mri, cgi)) {
		return;
	}

	NotePtr note = get_on_note (row_idx, mti, cgi);
	if (text.empty() || !note) {
		return;
	}

	if (TrackerUtils::is_number<int> (text, base ())) {
		set_note_channel (mti, mri, note, TrackerUtils::string_to_channel (text, base ()));
	}
}

void
Grid::set_note_channel (MtiIdx mti, MriIdx mri, NotePtr note, int ch)
{
	if (!note) {
		return;
	}

	if (0 <= ch && ch < 16 && ch != note->channel ()) {
		char const* opname = _("change note channel");

		// Define change command
		MidiModel::NoteDiffCommand* cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
		cmd->change (note, MidiModel::NoteDiffCommand::Channel, ch);

		// Apply change command
		apply_command (mti, mri, cmd);
	}
}

void
Grid::note_velocity_edited (const std::string& path, const std::string& text)
{
	set_note_velocity_text (editing.row_idx, editing.mti, editing.mri, editing.cgi, text);
	clear_editables ();
}

void
Grid::set_note_velocity_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text)
{
	NotePtr note = get_on_note (row_idx, mti, cgi);
	if (text.empty() || !note) {
		return;
	}

	// Ignore ***
	if (!is_note_displayable (row_idx, mti, mri, cgi)) {
		return;
	}

	// Parse the edited velocity and set the note velocity
	if (TrackerUtils::is_number<int> (text, base ())) {
		int vel = TrackerUtils::string_to_num<int> (text, base ());
		set_note_velocity (mti, mri, note, vel);
	}
}

void
Grid::set_note_velocity (MtiIdx mti, MriIdx mri, NotePtr note, int vel)
{
	if (!note) {
		return;
	}

	// Change if within acceptable boundaries and different than the previous
	// velocity
	if (0 <= vel && vel <= 127 && vel != note->velocity ()) {
		char const* opname = _("change note velocity");

		// Define change command
		MidiModel::NoteDiffCommand* cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
		cmd->change (note, MidiModel::NoteDiffCommand::Velocity, vel);

		// Apply change command
		apply_command (mti, mri, cmd);
	}
}

void
Grid::note_delay_edited (const std::string& path, const std::string& text)
{
	set_note_delay_text (editing.row_idx, editing.mti, editing.mri, editing.cgi, text);
	clear_editables ();
}

void
Grid::set_note_delay_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text)
{
	// Ignore ***
	if (!is_note_displayable (row_idx, mti, mri, cgi)) {
		return;
	}

	// Parse the edited delay and set note delay
	if (TrackerUtils::is_number<int> (text, base ())) {
		int delay = TrackerUtils::string_to_num<int> (text, base ());
		set_note_delay (row_idx, mti, mri, cgi, delay);
	}
}

void
Grid::set_note_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, int delay)
{
	NotePtr on_note = get_on_note (row_idx, mti, cgi);
	NotePtr off_note = get_off_note (row_idx, mti, cgi);
	char const* opname = _("change note delay");
	MidiModel::NoteDiffCommand* cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
	set_note_delay_update_cmd (on_note,  off_note, row_idx, mti, mri, delay, cmd);
	apply_command (mti, mri, cmd);
}

void
Grid::set_note_delay_update_cmd (NotePtr on_note,  NotePtr off_note, RowIdx row_idx, MtiIdx mti, MriIdx mri, int delay, MidiModel::NoteDiffCommand* cmd)
{
	if (!on_note && !off_note) {
		return;
	}

	// Get corresponding midi region pattern
	const MidiRegionPattern& mrp = pattern.midi_region_pattern (mti, mri);

	// Check if within acceptable boundaries
	if (delay < mrp.delay_ticks_min () || mrp.delay_ticks_max () < delay) {
		return;
	}

	if (on_note) {
		// Modify the start time and length according to the new on note delay

		// Change start time according to new delay
		int delta = delay - get_on_note_delay (on_note, row_idx, mti, mri);
		Temporal::Beats relative_beats = Temporal::Beats::ticks (delta);
		Temporal::Beats new_start = on_note->time () + relative_beats;
		// Make sure the new_start is still within the visible region
		if (new_start < mrp.start_beats) {
			new_start = mrp.start_beats;
			relative_beats = new_start - on_note->time ();
		}
		cmd->change (on_note, MidiModel::NoteDiffCommand::StartTime, new_start);

		// Adjust length so that the end time doesn't change
		Temporal::Beats new_length = on_note->length () - relative_beats;
		cmd->change (on_note, MidiModel::NoteDiffCommand::Length, new_length);

		if (off_note) {
			// There is an off note at the same row. Adjust its length as well.
			Temporal::Beats new_off_length = off_note->length () + relative_beats;
			cmd->change (off_note, MidiModel::NoteDiffCommand::Length, new_off_length);
		}
	}
	else if (off_note) {
		// There is only an off note. Modify its length accoding to the new off
		// note delay.
		int delta = delay - get_off_note_delay (off_note, row_idx, mti, mri);
		Temporal::Beats relative_beats = Temporal::Beats::ticks (delta);
		Temporal::Beats new_length = off_note->length () + relative_beats;
		// Make sure the off note is after the on note
		if (new_length < Temporal::Beats::ticks (1)) {
			new_length = Temporal::Beats::ticks (1);
		}
		// Make sure the off note doesn't go beyong the limit of the region
		if (mrp.end_beats < off_note->time () + new_length) {
			new_length = mrp.end_beats - off_note->time ();
		}
		cmd->change (off_note, MidiModel::NoteDiffCommand::Length, new_length);
	}
}

bool
Grid::note_interpolation_value (RowIdx row_idx, const Gtk::TreeViewColumn* col,
                                MtiIdx mti, CgiIdx cgi,
                                TrackerColumn::NoteType note_type,
                                MriIdx& mri, NotePtr& on_note, NotePtr& off_note,
                                double& value)
{
	if (!is_cell_defined (row_idx, col)) {
		return false;
	}

	mri = pattern.to_mri (row_idx, mti);
	if (mri < 0 || !is_note_displayable (row_idx, mti, mri, cgi)) {
		return false;
	}

	on_note = get_on_note (row_idx, mti, cgi);
	off_note = get_off_note (row_idx, mti, cgi);

	switch (note_type) {
	case TrackerColumn::NoteType::CHANNEL:
		if (!on_note) {
			return false;
		}
		value = on_note->channel ();
		return true;
	case TrackerColumn::NoteType::VELOCITY:
		if (!on_note) {
			return false;
		}
		value = on_note->velocity ();
		return true;
	case TrackerColumn::NoteType::DELAY:
		if (on_note) {
			value = get_on_note_delay (on_note, row_idx, mti, mri);
			return true;
		}
		if (off_note) {
			value = get_off_note_delay (off_note, row_idx, mti, mri);
			return true;
		}
		return false;
	default:
		return false;
	}
}

void
Grid::set_interpolated_note_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi,
                                   TrackerColumn::NoteType note_type,
                                   NotePtr on_note, NotePtr off_note, int value)
{
	switch (note_type) {
	case TrackerColumn::NoteType::CHANNEL:
		set_note_channel (mti, mri, on_note, value);
		break;
	case TrackerColumn::NoteType::VELOCITY:
		set_note_velocity (mti, mri, on_note, value);
		break;
	case TrackerColumn::NoteType::DELAY: {
		if (!on_note && !off_note) {
			break;
		}
		MidiModel::NoteDiffCommand* cmd =
			pattern.midi_model (mti, mri)->new_note_diff_command (_("interpolate note delay"));
		set_note_delay_update_cmd (on_note, off_note, row_idx, mti, mri, value, cmd);
		apply_command (mti, mri, cmd);
		break;
	}
	default:
		break;
	}
}

bool
Grid::automation_interpolation_value (RowIdx row_idx, const Gtk::TreeViewColumn* col,
                                      MtiIdx mti, CgiIdx cgi, const IDParameter& id_param,
                                      MriIdx& mri, bool& has_event, double& value)
{
	if (!is_cell_defined (row_idx, col)) {
		return false;
	}

	mri = pattern.to_mri (row_idx, mti);
	if (!is_automation_displayable (row_idx, mti, mri, id_param)) {
		return false;
	}

	const std::pair<double, bool> value_defined =
		pattern.get_automation_value (row_idx, mti, mri, id_param);
	has_event = value_defined.second;
	value = has_event ? value_defined.first :
		pattern.get_automation_interpolation_value (row_idx, mti, mri, id_param);

	return true;
}

bool
Grid::automation_interpolation_delay (RowIdx row_idx, const Gtk::TreeViewColumn* col,
                                      MtiIdx mti, CgiIdx cgi, const IDParameter& id_param,
                                      MriIdx& mri, int& delay)
{
	if (!is_cell_defined (row_idx, col)) {
		return false;
	}

	mri = pattern.to_mri (row_idx, mti);
	if (!is_automation_displayable (row_idx, mti, mri, id_param)) {
		return false;
	}

	const std::pair<int, bool> delay_defined =
		pattern.get_automation_delay (row_idx, mti, mri, id_param);
	if (!delay_defined.second) {
		return false;
	}

	delay = delay_defined.first;
	return true;
}

void
Grid::automation_edited (const std::string& path, const std::string& text)
{
	set_automation_value_text (editing.row_idx, editing.mti, editing.mri, editing.cgi, text);
	clear_editables ();
}

std::vector<Temporal::BBT_Time>
Grid::get_automation_bbt_seq (RowIdx rowi, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const
{
	return pattern.get_automation_bbt_seq (rowi, mti, mri, id_param);
}

std::pair<double, bool>
Grid::get_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	return pattern.get_automation_value (row_idx, mti, mri, id_param);
}

bool
Grid::has_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	return get_automation_value (row_idx, mti, mri, cgi).second;
}

std::vector<double>
Grid::get_automation_value_seq (RowIdx rowi, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const
{
	return pattern.get_automation_value_seq (rowi, mti, mri, id_param);
}

double
Grid::get_automation_interpolation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	return get_automation_interpolation_value (row_idx, mti, mri, id_param);
}

double
Grid::get_automation_interpolation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const
{
	return pattern.get_automation_interpolation_value (row_idx, mti, mri, id_param);
}

void
Grid::set_automation_value_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text)
{
	bool is_del = text.empty();
	bool is_valid = TrackerUtils::is_number<double> (text, base ());
	if (!is_del && !is_valid) {
		return;
	}

	// Can edit
	if (is_del) {
		delete_automation_value (row_idx, mti, mri, cgi);
	} else {
		double nval = TrackerUtils::string_to_num<double> (text, base ());
		set_automation_value (row_idx, mti, mri, cgi, nval);
	}
}

void
Grid::set_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, double val)
{
	// Ignore *** if configured as such
	if (skip_automation_stars (row_idx, mti, mri, cgi)) {
		return;
	}
	// NEXT.3: support ***

	// Find the parameter to automate
	IDParameter id_param = get_id_param (mti, cgi);

	// Find delay in case the value has to be created
	int delay = tracker_editor.main_toolbar.delay_spinner.get_value_as_int ();

	return pattern.set_automation_value (val, row_idx, mti, mri, id_param, delay);
}

void
Grid::delete_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi)
{
	// Ignore *** if configured as such
	if (skip_automation_stars (row_idx, mti, mri, cgi)) {
		return;
	}
	// NEXT.3: support ***

	if (has_automation_value (row_idx, mti, mri, cgi)) {
		IDParameter id_param = get_id_param (mti, cgi);
		pattern.delete_automation_value (row_idx, mti, mri, id_param);
	}
}

std::vector<int>
Grid::get_automation_delay_seq (RowIdx rowi, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const
{
	return pattern.get_automation_delay_seq (rowi, mti, mri, id_param);
}

void
Grid::automation_delay_edited (const std::string& path, const std::string& text)
{
	set_automation_delay_text (editing.row_idx, editing.mti, editing.mri, editing.cgi, text);
	clear_editables ();
}

std::pair<int, bool>
Grid::get_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	// Find the parameter to automate
	IDParameter id_param = get_id_param (mti, cgi);
	return pattern.get_automation_delay (row_idx, mti, mri, id_param);
}

bool
Grid::has_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	return get_automation_delay (row_idx, mti, mri, cgi).second;
}

void
Grid::set_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, int delay)
{
	IDParameter id_param = get_id_param (mti, cgi);
	return pattern.set_automation_delay (delay, row_idx, mti, mri, id_param);
}

void
Grid::delete_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi)
{
	if (has_automation_delay (row_idx, mti, mri, cgi)) {
		set_automation_delay (row_idx, mti, mri, cgi, 0);
	}
}

void
Grid::set_automation_delay_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text)
{
	bool is_del = text.empty();
	bool is_valid = TrackerUtils::is_number<int> (text, base ());
	if (!is_del && !is_valid) {
		return;
	}

	// Ignore ***
	if (!is_automation_displayable (row_idx, mti, mri, cgi)) {
		return;
	}

	// Check if within acceptable boundaries (NEXT: maybe clamp instead)
	int delay = TrackerUtils::string_to_num<int> (text, base ());
	// TODO: re-enable
	// if (delay < editing.mtp->delay_ticks_min () || editing.mtp->delay_ticks_max () < delay) {
	// 	return;
	// }

	// Can edit
	set_automation_delay (row_idx, mti, mri, cgi, delay);
}

double
Grid::lower (RowIdx row_idx, MtiIdx mti, const IDParameter& id_param) const
{
	return pattern.tps[mti]->lower (row_idx, id_param);
}

double
Grid::upper (RowIdx row_idx, MtiIdx mti, const IDParameter& id_param) const
{
	return pattern.tps[mti]->upper (row_idx, id_param);
}

void
Grid::apply_command (MtiIdx mti, MriIdx mri, MidiModel::NoteDiffCommand* cmd)
{
	if (!cmd) {
		return;
	}

	// Several edit paths (e.g. delete_note on an empty cell during a cut or a
	// paste) create a command with nothing to do.  Applying it would emit a
	// model change (and therefore schedule a redisplay) and create an empty
	// undo step for nothing.
	if (cmd->changes ().empty () &&
	    cmd->added_notes ().empty () &&
	    cmd->removed_notes ().empty ()) {
		delete cmd;
		return;
	}

	// A command that adds/removes a note or changes its start/length can move
	// notes between rows, and therefore invalidates the derived on/off maps.
	bool structural = cmd->adds_or_removes ();
	if (!structural) {
		for (const MidiModel::NoteDiffCommand::NoteChange& change : cmd->changes ()) {
			if (change.property == MidiModel::NoteDiffCommand::StartTime ||
			    change.property == MidiModel::NoteDiffCommand::Length) {
				structural = true;
				break;
			}
		}
	}

	pattern.apply_command (mti, mri, cmd);

	// During a multi-cell edit (cut/paste), keep the pattern's derived note
	// maps in sync with the model.  Normally the deferred redisplay does this,
	// but the paste loop needs to see the notes it has just inserted when
	// processing the next cell (otherwise every note looks like the last note
	// in the region and all off-note cells become no-ops).
	if (structural && tracker_editor.bulk_edit_in_progress ()) {
		pattern.midi_notes_pattern (mti, mri).update ();
	}
}

bool
Grid::skip_note_stars (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	return !is_note_displayable (row_idx, mti, mri, cgi)
		and !tracker_editor.main_toolbar.overwrite_star ();
}

bool
Grid::skip_automation_stars (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	return !is_automation_displayable (row_idx, mti, mri, cgi)
		and !tracker_editor.main_toolbar.overwrite_star ();
}
