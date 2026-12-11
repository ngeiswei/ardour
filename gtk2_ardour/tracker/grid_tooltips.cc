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
Grid::connect_tooltips ()
{
	set_has_tooltip ();
	signal_query_tooltip ().connect (sigc::mem_fun(*this, &Grid::set_tooltip), true);

	time_view.set_has_tooltip ();
	time_view.signal_query_tooltip ().connect (sigc::mem_fun (*this, &Grid::time_view_tooltip), true);
}

bool
Grid::set_tooltip (int x, int y, bool keyboard_tooltip, const Glib::RefPtr<Gtk::Tooltip>& tooltip)
{
	Gtk::TreeModel::Path path;
	TreeViewColumn* col;
	int cellx, celly;
	int binx, biny;

	convert_widget_to_bin_window_coords(x, y, binx, biny);

	if (!get_path_at_pos(binx, biny, path, col, cellx, celly))
		return false;

	RowIdx row_idx = to_row_index (path);
	MtiIdx mti = to_mti (col);
	MriIdx mri = to_mri (path, col);
	CgiIdx cgi = to_cgi (col);

	std::string tooltip_msg;
	if (time_column.get () == col) {
		tooltip_msg = time_tooltip_msg (row_idx);
	} else if (is_note_type (col)) {
		tooltip_msg = note_tooltip_msg (row_idx, mti, mri, cgi);
	} else if (is_automation_type (col)) {
		tooltip_msg = automation_tooltip_msg (row_idx, mti, mri, cgi);
	}

	if (tooltip_msg.empty())
		return false;

	tooltip->set_markup (_(tooltip_msg.c_str ()));
	set_tooltip_cell(tooltip, &path, col, 0);
	return true;
}

bool
Grid::time_view_tooltip (int x, int y, bool keyboard_tooltip, const Glib::RefPtr<Gtk::Tooltip>& tooltip)
{
	Gtk::TreeModel::Path path;
	TreeViewColumn* col;
	int cellx, celly;
	int binx, biny;

	time_view.convert_widget_to_bin_window_coords (x, y, binx, biny);

	if (!time_view.get_path_at_pos (binx, biny, path, col, cellx, celly)) {
		return false;
	}

	std::string tooltip_msg = time_tooltip_msg (to_row_index (path));
	if (tooltip_msg.empty ()) {
		return false;
	}

	tooltip->set_markup (_(tooltip_msg.c_str ()));
	time_view.set_tooltip_cell (tooltip, &path, col, 0);
	return true;
}

std::string
Grid::time_tooltip_msg (RowIdx row_idx) const
{
	Temporal::BBT_Time row_bbt = pattern.earliest_tp->bbt_at_row (row_idx);
	std::string dec_row = TrackerUtils::num_to_string (row_idx, 10);
	std::string hex_row = TrackerUtils::num_to_string (row_idx, 16);
	std::string dec_bbt = TrackerUtils::bbt_to_string (row_bbt, 10);
	std::string hex_bbt = TrackerUtils::bbt_to_string (row_bbt, 16);
	std::stringstream ss;
	ss << TrackerUtils::underline("Row") << " (Dec): "
	   << TrackerUtils::bold(dec_row) << ", "
	   << TrackerUtils::underline("BBT") << " (Dec): "
	   << TrackerUtils::bold(dec_bbt) << std::endl
	   << TrackerUtils::underline("Row") << " (Hex): "
	   << TrackerUtils::bold(hex_row) << ", "
	   << TrackerUtils::underline("BBT") << " (Hex): "
	   << TrackerUtils::bold(hex_bbt);
	return ss.str ();
}

std::string
Grid::on_note_tooltip_msg (NotePtr on_note, const MidiNotesPattern& mnp, RowIdx row_idx, MtiIdx mti, MriIdx mri)
{
	std::stringstream ss;
	Temporal::BBT_Time bbt = mnp.on_note_bbt (on_note);
	std::string note_name = ParameterDescriptor::midi_note_name (on_note->note ());
	int ch = on_note->channel ();
	int vel = on_note->velocity ();
	int delay = get_on_note_delay (on_note, row_idx, mti, mri);
	ss << TrackerUtils::underline("BBT") << ": "
		<< TrackerUtils::bold(TrackerUtils::bbt_to_string (bbt, base ())) << ", "
		<< TrackerUtils::underline("Note") << ": "
		<< TrackerUtils::bold(note_name) << ", "
		<< TrackerUtils::underline("Channel") << ": "
		<< TrackerUtils::bold(TrackerUtils::channel_to_string (ch, base ())) << ", "
		<< TrackerUtils::underline("Velocity") << ": "
		<< TrackerUtils::bold(TrackerUtils::num_to_string (vel, base ())) << ", "
		<< TrackerUtils::underline("Delay") << ": "
		<< TrackerUtils::bold(TrackerUtils::num_to_string (delay, base ()));
	return ss.str ();
}

std::string
Grid::off_note_tooltip_msg (NotePtr off_note, const MidiNotesPattern& mnp, RowIdx row_idx, MtiIdx mti, MriIdx mri)
{
	std::stringstream ss;
	Temporal::BBT_Time bbt = mnp.off_note_bbt (off_note);
	int ch = off_note->channel ();
	int delay = get_off_note_delay (off_note, row_idx, mti, mri);
	ss << TrackerUtils::underline("BBT") << ": "
		<< TrackerUtils::bold(TrackerUtils::bbt_to_string (bbt, base ())) << ", "
		<< TrackerUtils::underline("Note") << ": "
		<< TrackerUtils::bold("Off") << ", "
		<< TrackerUtils::underline("Channel") << ": "
		<< TrackerUtils::bold(TrackerUtils::channel_to_string (ch, base ())) << ", "
		<< TrackerUtils::underline("Delay") << ": "
		<< TrackerUtils::bold(TrackerUtils::num_to_string (delay, base ()));
	return ss.str ();
}

std::string
Grid::note_tooltip_msg (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi)
{
	size_t off_count = pattern.off_notes_count (row_idx, mti, mri, cgi);
	size_t on_count = pattern.on_notes_count (row_idx, mti, mri, cgi);
	if (0 < off_count || 0 < on_count) {
		std::stringstream ss;
		ss << TrackerUtils::underline("Track") << ": "
		   << "<b>" << pattern.tps[mti]->track->name () << "</b>" << std::endl;
		ss << TrackerUtils::underline("Region") << ": "
		   << "<b>" << pattern.midi_region (mti, mri)->name () << "</b>" << std::endl;
		ss << TrackerUtils::underline("Notes") << ":";
		const MidiNotesPattern& mnp = pattern.midi_notes_pattern (mti, mri);
		if (0 < off_count) {
			RowToNotesRange off_rng = pattern.off_notes_range (row_idx, mti, mri, cgi);
			for (; off_rng.first != off_rng.second; ++off_rng.first) {
				NotePtr off_note = off_rng.first->second;
				ss << std::endl << "  " << off_note_tooltip_msg (off_note, mnp, row_idx, mti, mri);
			}
		}
		if (0 < on_count) {
			RowToNotesRange on_rng = pattern.on_notes_range (row_idx, mti, mri, cgi);
			for (; on_rng.first != on_rng.second; ++on_rng.first) {
				NotePtr on_note = on_rng.first->second;
				ss << std::endl << "  " << on_note_tooltip_msg (on_note, mnp, row_idx, mti, mri);
			}
		}
		return ss.str ();
	}
	return std::string ();
}

std::string
Grid::automation_tooltip_msg (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi)
{
	IDParameter id_param = get_id_param (mti, cgi);
	std::stringstream ss;
	size_t count = pattern.control_events_count (row_idx, mti, mri, id_param);
	if (0 < count) {
		ss << TrackerUtils::underline("Track") << ": "
		   << TrackerUtils::bold(pattern.tps[mti]->track->name ()) << std::endl;
		if (0 <= mri) {
			ss << TrackerUtils::underline("Region") << ": "
			   << TrackerUtils::bold(pattern.midi_region (mti, mri)->name ()) << std::endl;
		}
		ss << TrackerUtils::underline("Parameter") << ": "
		   << TrackerUtils::bold(get_name (mti, id_param, false)) << std::endl;
		ss << TrackerUtils::underline("Values") << ":";

		std::vector<Temporal::BBT_Time> bbt_seq = pattern.get_automation_bbt_seq (row_idx, mti, mri, id_param);
		std::vector<double> value_seq = pattern.get_automation_value_seq (row_idx, mti, mri, id_param);
		std::vector<int>  delay_seq = pattern.get_automation_delay_seq (row_idx, mti, mri, id_param);
		size_t seq_size = bbt_seq.size ();

		// Make sure all sequences have the same size
		assert (seq_size == value_seq.size());
		assert (seq_size == delay_seq.size());

		for (size_t i = 0; i < seq_size; i++) {
			Temporal::BBT_Time bbt = bbt_seq[i];
			double value = value_seq[i];
			int delay = delay_seq[i];
			const int precision = 6;
			ss << std::endl << "  " << TrackerUtils::underline("BBT") << ": "
			   << TrackerUtils::bold(TrackerUtils::bbt_to_string (bbt, base ())) << ", "
			   << TrackerUtils::underline("Value") << ": "
			   << TrackerUtils::bold(TrackerUtils::num_to_string (value, base (), precision)) << ", "
			   << TrackerUtils::underline("Delay") << ": "
			   << TrackerUtils::bold(TrackerUtils::num_to_string (delay, base ()));
		}
		return ss.str ();
	} else {
		return "";
	}
}
