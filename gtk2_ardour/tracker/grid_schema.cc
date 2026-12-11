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

namespace {
	template <class T>
	std::vector<T>&
	ensure_size (std::vector<T>& vec, size_t size)
	{
		// Resize (not just grow): the lookup-table vectors used by the Grid
		// persist across schema rebuilds, so they must shrink back down when
		// the note/automation capacity decreases.  Otherwise stale column
		// indices from the previous (larger) schema survive and cause
		// out-of-range lookups in redisplay_visible_*().
		vec.resize (size);
		return vec;
	}

	template <class T>
	std::vector<std::vector<T> >&
	ensure_size_2d (std::vector<std::vector<T> >& vec, size_t dim1, size_t dim2)
	{
		ensure_size (vec, dim1);
		for (size_t i = 0; i < dim1; i++) {
			ensure_size (vec[i], dim2);
		}
		return vec;
	}

	// Round up n to a small chunk size so that minor column changes
	// don't repeatedly rebuild the model.
	size_t grow_chunk (size_t n)
	{
		const size_t chunk = 4;
		return ((n + chunk - 1) / chunk) * chunk;
	}
}



void
Grid::set_col_title (Gtk::TreeViewColumn* col, const std::string& title, const std::string& tooltip)
{
	Gtk::Label* l = Gtk::manage (new Label (title));
	ArdourWidgets::set_tooltip (*l, tooltip);
	col->set_widget (*l);
	l->show ();
}

ColIdx
Grid::select_available_automation_column (MtiIdx mti)
{
	// If this track has no free automation column, grow the automation
	// capacity by one chunk and rebuild the schema.  This is the
	// on-demand allocation path for automations.
	if (mti < 0 || mti >= (int)available_automation_columns.size () ||
	    available_automation_columns[mti].empty ()) {
		size_t cur = capacity_automation_tracks.empty () ? 0 : capacity_automation_tracks[0];
		rebuild_schema (grow_chunk (cur + 1));
		_force_full_redisplay = true;
	}

	// Find the next available column
	if (mti < 0 || mti >= (int)available_automation_columns.size () ||
	    available_automation_columns[mti].empty ()) {
		std::cout << "Warning: no more available automation column" << std::endl;
		return 0;
	}
	std::set<int>::iterator it = available_automation_columns[mti].begin ();
	ColIdx column = *it;
	available_automation_columns[mti].erase (it);

	return column;
}

ColIdx
Grid::add_main_automation_column (MtiIdx mti, const Evoral::Parameter& param)
{
	// Select the next available column
	ColIdx column = select_available_automation_column (mti);
	if (column == 0) {
		return column;
	}

	// Associate that column to the parameter
	IDParameter id_param (PBD::ID (0) /* id of main is assumed to be 0 */, param);
	col2params[mti].insert (IndexParamBimap::value_type (column, id_param)); // TODO: better put this knowledge in an inherited column

	// Set the column title and tooltip
	std::string long_name = get_name (mti, id_param, false);
	std::string short_name = get_name (mti, id_param, true);
	set_col_title (to_col (column), short_name, long_name);

	return column;
}

ColIdx
Grid::add_midi_automation_column (MtiIdx mti, const Evoral::Parameter& param)
{
	// Insert the corresponding automation control (and connect to the grid if
	// not already there)
	PBD::ID id (0); // id of MIDI is assumed to be 0
	pattern.insert (mti, id, param);

	// Select the next available column
	ColIdx column = select_available_automation_column (mti);
	if (column == 0) {
		return column;
	}

	// Associate that column to the parameter
	IDParameter id_param (id, param);
	col2params[mti].insert (IndexParamBimap::value_type (column, id_param));

	// Set the column title and tooltip
	std::string long_name = get_name (mti, id_param, false);
	std::string short_name = get_name (mti, id_param, true);
	set_col_title (to_col (column), short_name, long_name);

	return column;
}

/** Add a processor automation column and return its index, or zero if none
 * could be allocated.  Existing assignments are returned unchanged. */
ColIdx
Grid::add_processor_automation_column (MtiIdx mti, ProcessorPtr processor, const Evoral::Parameter& param)
{
	const IDParameter id_param (processor->id (), param);
	IndexParamBimap::right_const_iterator existing = col2params[mti].right.find (id_param);
	if (existing != col2params[mti].right.end ()) {
		return existing->second;
	}

	const ColIdx column = select_available_automation_column (mti);
	if (column == 0) {
		return 0;
	}

	col2params[mti].insert (IndexParamBimap::value_type (column, id_param));

	const std::string long_name = get_name (mti, id_param, false);
	const std::string short_name = get_name (mti, id_param, true);
	set_col_title (to_col (column), short_name, long_name);

	return column;
}

void
Grid::change_all_channel_tracks_visibility (MtiIdx mti, bool yn, const Evoral::Parameter& param)
{
	if (!pattern.tps[mti]->is_midi_track_pattern ()) {
		return;
	}

	const uint16_t selected_channels = pattern.tps[mti]->midi_track ()->get_playback_channel_mask ();

	for (uint8_t chn = 0; chn < 16; chn++) {
		if (selected_channels & (0x0001 << chn)) {

			Evoral::Parameter fully_qualified_param (param.type (), chn, param.id ());
			IDParameter id_param(PBD::ID(0), fully_qualified_param);
			CheckMenuItem* menu = tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->automation_child_menu_item (id_param);

			if (menu) {
				menu->set_active (yn);
			}
		}
	}
}

/** Toggle an automation column for a fully-specified Parameter (type,channel,id)
 *  Will add column if necessary.
 */
void
Grid::update_automation_column_visibility (MtiIdx mti, const IDParameter& id_param)
{
	if (!pattern.tps[mti]->is_midi_track_pattern ()) { // TODO: Why?  Shouldn't
	                                                   // that apply to audio
	                                                   // track as well?  If it
	                                                   // is specialized for
	                                                   // MIDI, that least it
	                                                   // should be clear in the
	                                                   // method name.
		return;
	}

	// Find menu item associated to this parameter
	CheckMenuItem* mitem = tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->automation_child_menu_item (id_param);
	assert (mitem);
	const bool showit = mitem->get_active ();

	// Find the column associated to this parameter, assign one if necessary
	IndexParamBimap::right_const_iterator it = col2params[mti].right.find (id_param);
	ColIdx column = (it == col2params[mti].right.end ()) || (it->second == 0) ?
		add_midi_automation_column (mti, id_param.second) : ColIdx (it->second);

	// Still no column available, skip
	if (column == 0) {
		return;
	}

	set_automation_column_visible (mti, id_param, column, showit);

	/* now trigger a redisplay */
	redisplay_grid_direct_call ();
}

bool
Grid::is_automation_visible (MtiIdx mti, const IDParameter& id_param) const
{
	IndexParamBimap::right_const_iterator it = col2params[mti].right.find (id_param);
	return it != col2params[mti].right.end () &&
		visible_automation_columns.find (it->second) != visible_automation_columns.end ();
}

void
Grid::set_automation_column_visible (MtiIdx mti, const IDParameter& id_param, ColIdx column, bool showit)
{
	if (showit) {
		visible_automation_columns.insert (column);
	} else {
		visible_automation_columns.erase (column);
	}
	set_param_enabled (mti, id_param, showit);
}

bool
Grid::has_visible_automation (MtiIdx mti) const
{
	for (IndexParamBimap::left_const_iterator it = col2params[mti].left.begin (); it != col2params[mti].left.end (); ++it) {
		if (it->first != 0 && TrackerUtils::is_in (it->first, visible_automation_columns)) {
			return true;
		}
	}
	return false;
}

bool
Grid::is_main_column_visible (ColIdx column) const
{
	return visible_automation_columns.find (column) != visible_automation_columns.end ();
}

bool
Grid::is_gain_visible (MtiIdx mti) const
{
	return is_main_column_visible (gain_columns[mti]);
};

bool
Grid::is_trim_visible (MtiIdx mti) const
{
	return is_main_column_visible (trim_columns[mti]);
};

bool
Grid::is_mute_visible (MtiIdx mti) const
{
	return is_main_column_visible (mute_columns[mti]);
};

bool
Grid::is_pan_visible (MtiIdx mti) const
{
	bool visible = !pan_columns[mti].empty();
	for (std::vector<int>::const_iterator it = pan_columns[mti].begin (); it != pan_columns[mti].end (); ++it) {
		visible = is_main_column_visible (*it);
		if (!visible) {
			break;
		}
	}
	return visible;
};

void
Grid::update_main_automation_column_visibility (MtiIdx mti, Gtk::CheckMenuItem* item, std::vector<int>& columns, const Evoral::Parameter& param)
{
	// Note: add_main_automation_column () may rebuild the whole column schema,
	// which clears and refills this vector (and can reallocate it).  Index it
	// only after the call, never hold a reference into it across the call.
	if (columns[mti] == 0) {
		columns[mti] = add_main_automation_column (mti, param);
	}

	// Still no column available, abort
	if (columns[mti] == 0) {
		return;
	}

	set_automation_column_visible (mti, IDParameter (PBD::ID (0), param), columns[mti], item->get_active ());

	/* now trigger a redisplay */
	redisplay_grid_direct_call ();
}

void
Grid::update_gain_column_visibility (MtiIdx mti)
{
	update_main_automation_column_visibility (mti,
	                                          tracker_editor.grid_header->track_headers[mti]->track_toolbar->gain_automation_item,
	                                          gain_columns, Evoral::Parameter (GainAutomation));
}

void
Grid::update_trim_column_visibility (MtiIdx mti)
{
	update_main_automation_column_visibility (mti,
	                                          tracker_editor.grid_header->track_headers[mti]->track_toolbar->trim_automation_item,
	                                          trim_columns, Evoral::Parameter (TrimAutomation));
}

void
Grid::update_mute_column_visibility (MtiIdx mti)
{
	update_main_automation_column_visibility (mti,
	                                          tracker_editor.grid_header->track_headers[mti]->track_toolbar->mute_automation_item,
	                                          mute_columns, Evoral::Parameter (MuteAutomation));
}

void
Grid::update_pan_columns_visibility (MtiIdx mti)
{
	const bool showit = tracker_editor.grid_header->track_headers[mti]->track_toolbar->pan_automation_item->get_active ();

	if (pan_columns[mti].empty()) {
		// Route::panner() may be null (for instance when no panner is
		// configured for the track's main output).  Pannable falls back to
		// its own automatable parameters when there is no panner, and is
		// also what TrackToolbar uses to decide whether pan automation
		// exists.
		std::shared_ptr<ARDOUR::Pannable> pannable = pattern.tps[mti]->track->pannable ();
		if (pannable) {
			std::set<Evoral::Parameter> const & params = pannable->what_can_be_automated ();
			for (std::set<Evoral::Parameter>::const_iterator p = params.begin (); p != params.end (); ++p) {
				pan_columns[mti].push_back (add_main_automation_column (mti, *p));
			}
		}
	}

	// Still no column available, abort
	if (pan_columns[mti].empty()) {
		return;
	}

	for (std::vector<int>::const_iterator it = pan_columns[mti].begin (); it != pan_columns[mti].end (); ++it) {
		IndexParamBimap::left_const_iterator c2p_it = col2params[mti].left.find (*it);
		if (c2p_it == col2params[mti].left.end ()) {
			continue;
		}
		set_automation_column_visible (mti, c2p_it->second, *it, showit);
	}

	/* now trigger a redisplay */
	redisplay_grid_direct_call ();
}

ColIdx
Grid::note_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return note_colnums[mti][cgi];
}

ColIdx
Grid::note_channel_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return note_channel_colnums[mti][cgi];
}

ColIdx
Grid::note_velocity_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return note_velocity_colnums[mti][cgi];
}

ColIdx
Grid::note_delay_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return note_delay_colnums[mti][cgi];
}

ColIdx
Grid::note_separator_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return note_separator_colnums[mti][cgi];
}

ColIdx
Grid::automation_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return automation_colnums[mti][cgi];
}

ColIdx
Grid::automation_delay_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return automation_delay_colnums[mti][cgi];
}

ColIdx
Grid::automation_separator_colnum (MtiIdx mti, CgiIdx cgi) const
{
	return automation_separator_colnums[mti][cgi];
}

void
Grid::init_columns ()
{
	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti < left_separator_columns.size ()) {
			continue;
		}

		left_separator_columns.push_back (nullptr);
		region_name_columns.push_back (nullptr);
		note_columns.emplace_back ();
		channel_columns.emplace_back ();
		velocity_columns.emplace_back ();
		delay_columns.emplace_back ();
		note_separator_columns.emplace_back ();
		automation_columns.emplace_back ();
		automation_delay_columns.emplace_back ();
		automation_separator_columns.emplace_back ();
		right_separator_columns.push_back (nullptr);
		track_separator_columns.push_back (nullptr);
	}
}

bool
Grid::ensure_schema ()
{
	if (editing.editable) {
		return false;
	}

	size_t req_tracks = pattern.tps.size ();
	size_t req_notes = 0;
	size_t req_auto = 0;
	for (size_t mti = 0; mti < req_tracks; mti++) {
		if (pattern.tps[mti]->is_midi_track_pattern ()) {
			req_notes = std::max (req_notes, (size_t)pattern.tps[mti]->midi_track_pattern ()->get_ntracks ());
		}
		size_t auto_count = 0;
		if (mti < col2params.size ()) {
			for (IndexParamBimap::left_const_iterator it = col2params[mti].left.begin ();
			     it != col2params[mti].left.end (); ++it) {
				if (it->first != 0) {
					auto_count++;
				}
			}
		}
		req_auto = std::max (req_auto, auto_count);
	}
	req_notes = grow_chunk (req_notes);
	req_auto = grow_chunk (req_auto);

	bool need_rebuild = false;
	if (req_tracks > capacity_tracks) {
		need_rebuild = true;
	}
	for (size_t mti = 0; mti < req_tracks && !need_rebuild; mti++) {
		if (mti >= capacity_note_tracks.size () ||
		    req_notes > capacity_note_tracks[mti]) {
			need_rebuild = true;
		}
		if (mti >= capacity_automation_tracks.size () ||
		    req_auto > capacity_automation_tracks[mti]) {
			need_rebuild = true;
		}
	}

	if (!need_rebuild) {
		return false;
	}

	rebuild_schema ();
	return true;
}

void
Grid::rebuild_schema (size_t nauto_hint)
{
	size_t ntracks = pattern.tps.size ();

	// Freeze window updates while tearing down and rebuilding the columns
	// and model.  This batches the remove_all_columns()/append/set_model()
	// work into a single redraw so the TreeView doesn't visibly flash when a
	// column is added or removed.  Freeze the whole tracker-editor window so
	// that header/column/content/width changes are all batched together.
	Glib::RefPtr<Gdk::Window> window = tracker_editor.get_window ();
	if (window) {
		window->freeze_updates ();
	}

	// Remember logical cursor position in case TreeViewColumn pointers
	// become invalid.
	int saved_row_idx = cursor.row_idx;
	TrackerColumn::NoteType saved_note_type = cursor.note_type;
	TrackerColumn::AutomationType saved_auto_type = cursor.automation_type;
	bool saved_is_note = cursor.is_note_type;
	int saved_mti = cursor.mti;
	int saved_cgi = cursor.cgi;

	// Preserve automation parameter assignments by cgi.  Column indices will
	// change after rebuild, but cgi (schema position) stays the same.
	std::vector<std::map<int, IDParameter>> saved_cgi_to_param (ntracks);
	for (size_t mti = 0; mti < ntracks && mti < col2params.size () && mti < col2auto_cgi.size (); mti++) {
		for (IndexParamBimap::left_const_iterator it = col2params[mti].left.begin ();
		     it != col2params[mti].left.end (); ++it) {
			if (it->first == 0) {
				continue;
			}
			IndexBimap::left_const_iterator cac_it = col2auto_cgi[mti].left.find (it->first);
			if (cac_it != col2auto_cgi[mti].left.end ()) {
				saved_cgi_to_param[mti].insert (std::make_pair (cac_it->second, it->second));
			}
		}
	}

	// Preserve visibility state per parameter.  After rebuild we will map each
	// visible parameter to its new column index.
	std::set<int> saved_visible_automation_columns = visible_automation_columns;
	std::vector<std::set<IDParameter>> saved_visible_params (ntracks);
	std::vector<std::vector<IDParameter>> saved_pan_params (ntracks);
	for (size_t mti = 0; mti < ntracks; mti++) {
		if (mti < gain_columns.size () && gain_columns[mti] != 0 &&
		    saved_visible_automation_columns.find (gain_columns[mti]) != saved_visible_automation_columns.end ()) {
			saved_visible_params[mti].insert (IDParameter (PBD::ID (0), Evoral::Parameter (GainAutomation)));
		}
		if (mti < trim_columns.size () && trim_columns[mti] != 0 &&
		    saved_visible_automation_columns.find (trim_columns[mti]) != saved_visible_automation_columns.end ()) {
			saved_visible_params[mti].insert (IDParameter (PBD::ID (0), Evoral::Parameter (TrimAutomation)));
		}
		if (mti < mute_columns.size () && mute_columns[mti] != 0 &&
		    saved_visible_automation_columns.find (mute_columns[mti]) != saved_visible_automation_columns.end ()) {
			saved_visible_params[mti].insert (IDParameter (PBD::ID (0), Evoral::Parameter (MuteAutomation)));
		}
		if (mti < pan_columns.size () && mti < col2params.size ()) {
			for (std::vector<int>::const_iterator it = pan_columns[mti].begin (); it != pan_columns[mti].end (); ++it) {
				IndexParamBimap::left_const_iterator cp_it = col2params[mti].left.find (*it);
				if (cp_it != col2params[mti].left.end ()) {
					saved_pan_params[mti].push_back (cp_it->second);
					if (saved_visible_automation_columns.find (*it) != saved_visible_automation_columns.end ()) {
						saved_visible_params[mti].insert (cp_it->second);
					}
				}
			}
		}
		if (mti < col2params.size ()) {
			for (IndexParamBimap::left_const_iterator it = col2params[mti].left.begin ();
			     it != col2params[mti].left.end (); ++it) {
				if (it->first != 0 &&
				    saved_visible_automation_columns.find (it->first) != saved_visible_automation_columns.end ()) {
					saved_visible_params[mti].insert (it->second);
				}
			}
		}
	}

	// Drop old columns from the TreeView (and the frozen time view).
	remove_all_columns ();
	time_view.remove_all_columns ();

	// Destroy old TreeView column widgets and clear all containers so that
	// setup_data_columns() performs a fresh build.
	time_column.reset ();
	left_separator_columns.clear ();
	region_name_columns.clear ();
	note_columns.clear ();
	channel_columns.clear ();
	velocity_columns.clear ();
	delay_columns.clear ();
	note_separator_columns.clear ();
	automation_columns.clear ();
	automation_delay_columns.clear ();
	automation_separator_columns.clear ();
	right_separator_columns.clear ();
	track_separator_columns.clear ();
	gain_columns.clear ();
	trim_columns.clear ();
	mute_columns.clear ();
	col2params.clear ();
	col2auto_cgi.clear ();
	pan_columns.clear ();
	available_automation_columns.clear ();
	visible_automation_columns.clear ();

	// Compute new capacities per track.
	size_t nnotes = 0;
	size_t nauto = 0;
	for (size_t mti = 0; mti < ntracks; mti++) {
		size_t req_notes = pattern.tps[mti]->is_midi_track_pattern ()
			? pattern.tps[mti]->midi_track_pattern ()->get_ntracks ()
			: 0;
		size_t req_auto = saved_cgi_to_param[mti].size ();
		nnotes = std::max (nnotes, req_notes);
		nauto = std::max (nauto, req_auto);
	}
	nnotes = grow_chunk (nnotes);
	nauto = grow_chunk (std::max (nauto, nauto_hint));

	capacity_tracks = ntracks;
	capacity_note_tracks.assign (ntracks, nnotes);
	capacity_automation_tracks.assign (ntracks, nauto);

	// Re-create widget containers pre-sized to the new capacities so that
	// setup_data_columns() can assign by index ([mti][cgi] = ...).
	for (size_t mti = 0; mti < ntracks; mti++) {
		left_separator_columns.push_back (nullptr);
		region_name_columns.push_back (nullptr);
		note_columns.emplace_back (nnotes);
		channel_columns.emplace_back (nnotes);
		velocity_columns.emplace_back (nnotes);
		delay_columns.emplace_back (nnotes);
		note_separator_columns.emplace_back (nnotes);
		automation_columns.emplace_back (nauto);
		automation_delay_columns.emplace_back (nauto);
		automation_separator_columns.emplace_back (nauto);
		right_separator_columns.push_back (nullptr);
		track_separator_columns.push_back (nullptr);
	}

	// Drop the old model and column record.
	columns.reset ();
	model.clear ();

	// The old model rows are gone, so the cached cursor.row is now a stale
	// TreeModel::Row referencing freed storage.  Invalidate cursor.row_idx so
	// that redisplay_row_background()/unset_underline_current_step_edit_cell()
	// bail out via their INVALID_ROW guards instead of dereferencing it.
	// Likewise, cursor.column points into the old TreeViewColumn set which is
	// about to be deleted: clear it so that a cursor with no restorable row
	// cannot leave a dangling column pointer behind.  The code below restores
	// the column if the saved logical cursor position is still valid.
	cursor.row = Gtk::TreeModel::Row ();
	cursor.row_idx = BasePattern::INVALID_ROW;
	cursor.column = 0;
	cursor.col_idx = BasePattern::INVALID_COL;
	cursor.mti = -1;
	cursor.cgi = BasePattern::INVALID_CGI;
	cursor.note_type = TrackerColumn::NoteType::NOTE;
	cursor.automation_type = TrackerColumn::AutomationType::AUTOMATION_SEPARATOR;
	cursor.is_note_type = true;

	// Create fresh model columns with the new capacities.
	columns.reset (new GridModelColumns ());
	columns->ensure_tracks (ntracks, nnotes, nauto);
	columns->add_all_columns (ntracks, nnotes, nauto);

	// Create model and columns.
	model = ListStore::create (*columns);
	_fresh_rows = true;
	set_models ();

	// The model rows were just dropped: force the left/right separator colors to
	// be reapplied even if neither the track colors nor the row count changed.
	_left_right_separator_nrows = -1;

	// Resize dynamic lookup tables.
	ensure_size_2d (note_colnums, ntracks, nnotes);
	ensure_size_2d (note_channel_colnums, ntracks, nnotes);
	ensure_size_2d (note_velocity_colnums, ntracks, nnotes);
	ensure_size_2d (note_delay_colnums, ntracks, nnotes);
	ensure_size_2d (note_separator_colnums, ntracks, nnotes);
	ensure_size_2d (automation_colnums, ntracks, nauto);
	ensure_size_2d (automation_delay_colnums, ntracks, nauto);
	ensure_size_2d (automation_separator_colnums, ntracks, nauto);

	// Rebuild TreeView columns from scratch.
	setup_time_column ();
	setup_data_columns ();

	// Restore automation parameter assignments using the preserved
	// cgi-to-parameter mapping.
	for (size_t mti = 0; mti < ntracks; mti++) {
		for (std::map<int, IDParameter>::const_iterator it = saved_cgi_to_param[mti].begin ();
		     it != saved_cgi_to_param[mti].end (); ++it) {
			CgiIdx cgi = it->first;
			const IDParameter& id_param = it->second;
			if (cgi < 0 || cgi >= (int)automation_colnums[mti].size ()) {
				continue;
			}
			int new_col = automation_colnums[mti][cgi];
			col2params[mti].insert (IndexParamBimap::value_type (new_col, id_param));
			available_automation_columns[mti].erase (new_col);

			std::string long_name = get_name (mti, id_param, false);
			std::string short_name = get_name (mti, id_param, true);
			Gtk::TreeViewColumn* col = to_col (new_col);
			if (col) {
				set_col_title (col, short_name, long_name);
			}
		}
	}

	// Restore main automation column variables.
	for (size_t mti = 0; mti < ntracks; mti++) {
		for (IndexParamBimap::right_const_iterator it = col2params[mti].right.begin ();
		     it != col2params[mti].right.end (); ++it) {
			const Evoral::Parameter& param = it->first.second;
			if (param == Evoral::Parameter (GainAutomation)) {
				gain_columns[mti] = it->second;
			} else if (param == Evoral::Parameter (TrimAutomation)) {
				trim_columns[mti] = it->second;
			} else if (param == Evoral::Parameter (MuteAutomation)) {
				mute_columns[mti] = it->second;
			}
		}
	}

	// Restore pan column indices using the preserved pan parameters.
	for (size_t mti = 0; mti < ntracks; mti++) {
		for (std::vector<IDParameter>::const_iterator it = saved_pan_params[mti].begin ();
		     it != saved_pan_params[mti].end (); ++it) {
			IndexParamBimap::right_const_iterator cp_it = col2params[mti].right.find (*it);
			if (cp_it != col2params[mti].right.end ()) {
				pan_columns[mti].push_back (cp_it->second);
			}
		}
	}

	// Restore visibility using the preserved parameter set.
	for (size_t mti = 0; mti < ntracks; mti++) {
		for (std::set<IDParameter>::const_iterator it = saved_visible_params[mti].begin ();
		     it != saved_visible_params[mti].end (); ++it) {
			IndexParamBimap::right_const_iterator cp_it = col2params[mti].right.find (*it);
			if (cp_it != col2params[mti].right.end ()) {
				visible_automation_columns.insert (cp_it->second);
			}
		}
	}

	// Re-apply visibility of all columns.
	redisplay_visible_automation ();
	redisplay_visible_automation_delay ();
	redisplay_visible_automation_separator ();
	redisplay_visible_note ();
	redisplay_visible_channel ();
	redisplay_visible_velocity ();
	redisplay_visible_delay ();
	redisplay_visible_note_separator ();
	for (size_t mti = 0; mti < ntracks; mti++) {
		redisplay_visible_left_separator (mti);
		redisplay_visible_right_separator (mti);
	}
	redisplay_track_separator_columns ();

	// Restore cursor by logical position.
	if (saved_row_idx != BasePattern::INVALID_ROW && saved_mti >= 0) {
		Gtk::TreeViewColumn* col = 0;
		if (saved_is_note) {
			switch (saved_note_type) {
			case TrackerColumn::NoteType::NOTE:
				col = saved_mti < (int)note_columns.size () && saved_cgi < (int)note_columns[saved_mti].size ()
					? note_columns[saved_mti][saved_cgi].get () : 0;
				break;
			case TrackerColumn::NoteType::CHANNEL:
				col = saved_mti < (int)channel_columns.size () && saved_cgi < (int)channel_columns[saved_mti].size ()
					? channel_columns[saved_mti][saved_cgi].get () : 0;
				break;
			case TrackerColumn::NoteType::VELOCITY:
				col = saved_mti < (int)velocity_columns.size () && saved_cgi < (int)velocity_columns[saved_mti].size ()
					? velocity_columns[saved_mti][saved_cgi].get () : 0;
				break;
			case TrackerColumn::NoteType::DELAY:
				col = saved_mti < (int)delay_columns.size () && saved_cgi < (int)delay_columns[saved_mti].size ()
					? delay_columns[saved_mti][saved_cgi].get () : 0;
				break;
			default:
				break;
			}
		} else {
			switch (saved_auto_type) {
			case TrackerColumn::AutomationType::AUTOMATION:
				col = saved_mti < (int)automation_columns.size () && saved_cgi < (int)automation_columns[saved_mti].size ()
					? automation_columns[saved_mti][saved_cgi].get () : 0;
				break;
			case TrackerColumn::AutomationType::AUTOMATION_DELAY:
				col = saved_mti < (int)automation_delay_columns.size () && saved_cgi < (int)automation_delay_columns[saved_mti].size ()
					? automation_delay_columns[saved_mti][saved_cgi].get () : 0;
				break;
			default:
				break;
			}
		}
		if (col) {
			// Do NOT call set_current_cursor() here: the model has just been
			// recreated and has no rows yet, so a full cursor restore would
			// dereference an empty model.  Instead, only repoint the column
			// pointer and its metadata; the row/cursor itself is restored
			// later by redisplay_current_row() once rows are repopulated.
			cursor.column = col;
			cursor.col_idx = to_col_index (col);
			cursor.mti = saved_mti;
			cursor.cgi = saved_cgi;
			cursor.note_type = saved_note_type;
			cursor.automation_type = saved_auto_type;
			cursor.is_note_type = saved_is_note;
			if (saved_mti >= 0 && saved_mti < (int)pattern.tps.size ()) {
				cursor.current_tp = pattern.tps[saved_mti].get ();
			}
		} else {
			cursor.column = 0;
			cursor.col_idx = BasePattern::INVALID_COL;
		}
	}

	// Thaw the window frozen at the top of rebuild_schema().
	if (window) {
		window->thaw_updates ();
	}
}

void
Grid::init_model ()
{
	if (!columns) {
		return;
	}
	if (!model) {
		model = ListStore::create (*columns);
		_fresh_rows = true;
		set_models ();
	}
}

void
Grid::set_models ()
{
	set_model (model);
	time_view.set_model (model);
}

TreeViewColumn*
Grid::first_defined_col ()
{
	std::vector<TreeViewColumn*> cols = (std::vector<TreeViewColumn*>)get_columns ();

	for (int i = 0; i < (int)cols.size (); i++) {
		if (cols[i]->get_visible () && is_editable (cols[i]) && is_cell_defined (cursor.path, cols[i])) {
			return cols[i];
		}
	}

	return nullptr;
}

void
Grid::set_right_separator_width (MtiIdx mti, int width)
{
	right_separator_columns[mti]->set_min_width (width);
	right_separator_columns[mti]->set_max_width (width);
}

int
Grid::get_track_width_without_right (MtiIdx mti) const
{
	return get_track_width (mti) - get_right_separator_width (mti);
}

bool
Grid::is_valid_note_column (MtiIdx mti, CgiIdx cgi) const
{
	if (!columns || mti < 0 || (size_t)mti >= columns->note_name.size ()) {
		return false;
	}
	return 0 <= cgi && (size_t)cgi < columns->note_name[mti].size ();
}

bool
Grid::is_valid_automation_column (MtiIdx mti, CgiIdx cgi) const
{
	if (!columns || mti < 0 || (size_t)mti >= columns->automation.size ()) {
		return false;
	}
	return 0 <= cgi && (size_t)cgi < columns->automation[mti].size ();
}

int
Grid::get_time_width () const
{
	return time_column->get_width ();
}

int
Grid::get_track_width (MtiIdx mti) const
{
	int width = 0;
	width += left_separator_columns[mti]->get_width ();
	if (region_name_columns[mti]->get_visible ()) {
		width += region_name_columns[mti]->get_width ();
	}
	for (size_t cgi = 0; cgi < note_columns[mti].size (); cgi++) {
		if (note_columns[mti][cgi]->get_visible ()) {
			width += note_columns[mti][cgi]->get_width ();
		}
		if (channel_columns[mti][cgi]->get_visible ()) {
			width += channel_columns[mti][cgi]->get_width ();
		}
		if (velocity_columns[mti][cgi]->get_visible ()) {
			width += velocity_columns[mti][cgi]->get_width ();
		}
		if (delay_columns[mti][cgi]->get_visible ()) {
			width += delay_columns[mti][cgi]->get_width ();
		}
		if (note_separator_columns[mti][cgi]->get_visible ()) {
			width += note_separator_columns[mti][cgi]->get_width ();
		}
	}
	for (size_t cgi = 0; cgi < automation_columns[mti].size (); cgi++) {
		if (automation_columns[mti][cgi]->get_visible ()) {
			width += automation_columns[mti][cgi]->get_width ();
		}
		if (automation_delay_columns[mti][cgi]->get_visible ()) {
			width += automation_delay_columns[mti][cgi]->get_width ();
		}
		if (automation_separator_columns[mti][cgi]->get_visible ()) {
			width += automation_separator_columns[mti][cgi]->get_width ();
		}
	}
	width += right_separator_columns[mti]->get_width ();
	return width;
}

int
Grid::get_right_separator_width (MtiIdx mti) const
{
	return right_separator_columns[mti]->get_width ();
}

int
Grid::get_track_separator_width () const
{
	return TRACK_SEPARATOR_WIDTH;
}

std::string
Grid::get_name (MtiIdx mti, const IDParameter& id_param, bool shorten) const
{
	std::string long_name = pattern.get_name (mti, id_param);
	size_t tl = 7;               // target length
	return shorten ? PBD::short_version(long_name, tl) : long_name;
}

IDParameter
Grid::get_id_param (MtiIdx mti, CgiIdx cgi) const
{
	IndexBimap::right_const_iterator ac_it = col2auto_cgi[mti].right.find (cgi);
	if (ac_it == col2auto_cgi[mti].right.end ()) {
		return TrackerUtils::defaultIDParameter ();
	}
	int edited_colnum = ac_it->second;
	IndexParamBimap::left_const_iterator it = col2params[mti].left.find (edited_colnum);
	if (it == col2params[mti].left.end ()) {
		return TrackerUtils::defaultIDParameter ();
	}
	return it->second;
}

CgiIdx
Grid::to_cgi (MtiIdx mti, const PBD::ID& id, const Evoral::Parameter& param) const
{
	IDParameter id_param (id, param);
	return to_cgi (mti, id_param);
}

CgiIdx
Grid::to_cgi (MtiIdx mti, const IDParameter& id_param) const
{
	IndexParamBimap::right_const_iterator cp_it = col2params[mti].right.find (id_param);
	if (cp_it == col2params[mti].right.end ()) {
		return BasePattern::INVALID_CGI;
	}
	int coli = cp_it->second;
	IndexBimap::left_const_iterator cac_it = col2auto_cgi[mti].left.find (coli);
	if (cac_it == col2auto_cgi[mti].left.end ()) {
		return BasePattern::INVALID_CGI;
	}
	return cac_it->second;
}

void
Grid::setup_data_columns ()
{
	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti < gain_columns.size ()) {
			redisplay_visible_left_separator (mti);
			redisplay_visible_right_separator (mti);
			redisplay_track_separator (mti);
			continue;
		}

		setup_left_separator_column (mti);
		setup_region_name_column (mti);

		// Setup column info
		gain_columns.push_back (0);
		trim_columns.push_back (0);
		mute_columns.push_back (0);
		col2params.push_back (IndexParamBimap ());
		col2auto_cgi.push_back (IndexBimap ());
		pan_columns.push_back (std::vector<int> ());
		available_automation_columns.push_back (std::set<int> ());

		// Instantiate note tracks according to current schema capacity.
		for (size_t cgi = 0; cgi < capacity_note_tracks[mti]; cgi++) {
			setup_note_column (mti, cgi);
			setup_note_channel_column (mti, cgi);
			setup_note_velocity_column (mti, cgi);
			setup_note_delay_column (mti, cgi);
			setup_note_separator_column (mti, cgi);
		}

		// Instantiate automation tracks according to current schema capacity.
		for (size_t cgi = 0; cgi < capacity_automation_tracks[mti]; cgi++) {
			setup_automation_column (mti, cgi);
			setup_automation_delay_column (mti, cgi);
			setup_automation_separator_column (mti, cgi);
		}

		setup_right_separator_column (mti);
		setup_track_separator_column (mti);
	}

	// Both views now have all their columns; give their cells the configured
	// tracker font and the same explicit height so the rows cannot drift.
	apply_cell_font ();
	sync_row_height ();
}

void
Grid::setup_left_separator_column (MtiIdx mti)
{
	left_separator_columns[mti] = std::make_unique<TreeViewColumn> ("", columns->left_separator[mti]);
	CellRenderer* left_separator_cellrenderer = left_separator_columns[mti]->get_first_cell_renderer ();

	// Link to color attributes
	left_separator_columns[mti]->add_attribute (left_separator_cellrenderer->property_cell_background_gdk (), columns->_left_right_separator_background_color[mti]);

	// Set width
	left_separator_columns[mti]->set_min_width (LEFT_RIGHT_SEPARATOR_WIDTH);
	left_separator_columns[mti]->set_max_width (LEFT_RIGHT_SEPARATOR_WIDTH);

	append_column (*left_separator_columns[mti]);
}

void
Grid::setup_region_name_column (MtiIdx mti)
{
	std::string label ("");
	region_name_columns[mti] = std::make_unique<TreeViewColumn> (label, columns->region_name[mti]);

	append_column (*region_name_columns[mti]);

	region_name_columns[mti]->set_visible (false);
}

void
Grid::setup_note_column (MtiIdx mti, CgiIdx cgi)
{
	note_colnums[mti][cgi] = get_columns ().size ();
	// TODO: maybe put the information of the mti, cgi, midi_note_type or automation_type in the TreeViewColumn
	note_columns[mti][cgi] = std::make_unique<NoteColumn> (columns->note_name[mti][cgi], mti, cgi);
	CellRendererText* note_cellrenderer = dynamic_cast<CellRendererText*> (note_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attributes
	note_columns[mti][cgi]->add_attribute (note_cellrenderer->property_cell_background_gdk (), columns->_note_background_color[mti][cgi]);
	note_columns[mti][cgi]->add_attribute (note_cellrenderer->property_foreground_gdk (), columns->_note_foreground_color[mti][cgi]);

	// Link to editing methods
	// NEXT: refactor
	note_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_note_started), mti, cgi));
	note_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	note_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::note_edited));
	note_cellrenderer->property_editable () = true;

	note_columns[mti][cgi]->set_cell_data_func (*note_cellrenderer,
		sigc::bind (sigc::mem_fun (*this, &Grid::note_cell_data), mti, cgi, TrackerColumn::NoteType::NOTE));

	append_column (*note_columns[mti][cgi]);
}

void
Grid::setup_note_channel_column (MtiIdx mti, CgiIdx cgi)
{
	note_channel_colnums[mti][cgi] = get_columns ().size ();
	channel_columns[mti][cgi] = std::make_unique<ChannelColumn> (columns->channel[mti][cgi], mti, cgi);
	CellRendererText* channel_cellrenderer = dynamic_cast<CellRendererText*> (channel_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attribute
	channel_columns[mti][cgi]->add_attribute (channel_cellrenderer->property_cell_background_gdk (), columns->_channel_background_color[mti][cgi]);
	channel_columns[mti][cgi]->add_attribute (channel_cellrenderer->property_foreground_gdk (), columns->_channel_foreground_color[mti][cgi]);

	// Link attributes
	channel_columns[mti][cgi]->add_attribute (channel_cellrenderer->property_attributes (), columns->_channel_attributes[mti][cgi]);

	// Link to editing methods
	channel_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_note_channel_started), mti, cgi));
	channel_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	channel_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::note_channel_edited));
	channel_cellrenderer->property_editable () = true;

	channel_columns[mti][cgi]->set_cell_data_func (*channel_cellrenderer,
		sigc::bind (sigc::mem_fun (*this, &Grid::note_cell_data), mti, cgi, TrackerColumn::NoteType::CHANNEL));

	append_column (*channel_columns[mti][cgi]);
}

void
Grid::setup_note_velocity_column (MtiIdx mti, CgiIdx cgi)
{
	note_velocity_colnums[mti][cgi] = get_columns ().size ();
	velocity_columns[mti][cgi] = std::make_unique<VelocityColumn> (columns->velocity[mti][cgi], mti, cgi);
	CellRendererText* velocity_cellrenderer = dynamic_cast<CellRendererText*> (velocity_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attribute
	velocity_columns[mti][cgi]->add_attribute (velocity_cellrenderer->property_cell_background_gdk (), columns->_velocity_background_color[mti][cgi]);
	velocity_columns[mti][cgi]->add_attribute (velocity_cellrenderer->property_foreground_gdk (), columns->_velocity_foreground_color[mti][cgi]);

	// Link to attributes
	velocity_columns[mti][cgi]->add_attribute (velocity_cellrenderer->property_attributes (), columns->_velocity_attributes[mti][cgi]);

	// Link to alignment
	// TODO: support aligment
	velocity_columns[mti][cgi]->add_attribute (velocity_cellrenderer->property_alignment (), columns->_velocity_alignment[mti][cgi]);
	// velocity_cellrenderer->property_alignment () = Pango::Alignment::ALIGN_RIGHT;

	// Link to editing methods
	velocity_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_note_velocity_started), mti, cgi));
	velocity_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	velocity_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::note_velocity_edited));
	velocity_cellrenderer->property_editable () = true;

	velocity_columns[mti][cgi]->set_cell_data_func (*velocity_cellrenderer,
		sigc::bind (sigc::mem_fun (*this, &Grid::note_cell_data), mti, cgi, TrackerColumn::NoteType::VELOCITY));

	append_column (*velocity_columns[mti][cgi]);
}

void
Grid::setup_note_delay_column (MtiIdx mti, CgiIdx cgi)
{
	note_delay_colnums[mti][cgi] = get_columns ().size ();
	delay_columns[mti][cgi] = std::make_unique<DelayColumn> (columns->delay[mti][cgi], mti, cgi);
	CellRendererText* delay_cellrenderer = dynamic_cast<CellRendererText*> (delay_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attribute
	delay_columns[mti][cgi]->add_attribute (delay_cellrenderer->property_cell_background_gdk (), columns->_delay_background_color[mti][cgi]);
	delay_columns[mti][cgi]->add_attribute (delay_cellrenderer->property_foreground_gdk (), columns->_delay_foreground_color[mti][cgi]);

	// Link attributes
	delay_columns[mti][cgi]->add_attribute (delay_cellrenderer->property_attributes (), columns->_delay_attributes[mti][cgi]);

	// Link to editing methods
	delay_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_note_delay_started), mti, cgi));
	delay_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	delay_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::note_delay_edited));
	delay_cellrenderer->property_editable () = true;

	delay_columns[mti][cgi]->set_cell_data_func (*delay_cellrenderer,
		sigc::bind (sigc::mem_fun (*this, &Grid::note_cell_data), mti, cgi, TrackerColumn::NoteType::DELAY));

	append_column (*delay_columns[mti][cgi]);
}

void
Grid::setup_note_separator_column (MtiIdx mti, CgiIdx cgi)
{
	note_separator_colnums[mti][cgi] = get_columns ().size ();
	note_separator_columns[mti][cgi] = std::make_unique<TreeViewColumn> ("", columns->_note_empty[mti][cgi]);

	// Set width
	note_separator_columns[mti][cgi]->set_min_width (GROUP_SEPARATOR_WIDTH);
	note_separator_columns[mti][cgi]->set_max_width (GROUP_SEPARATOR_WIDTH);

	append_column (*note_separator_columns[mti][cgi]);
}

void
Grid::setup_automation_column (MtiIdx mti, CgiIdx cgi)
{
	automation_colnums[mti][cgi] = get_columns ().size ();
	automation_columns[mti][cgi] = std::make_unique<AutomationColumn> (columns->automation[mti][cgi], mti, cgi);
	CellRendererText* automation_cellrenderer = dynamic_cast<CellRendererText*> (automation_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attributes
	automation_columns[mti][cgi]->add_attribute (automation_cellrenderer->property_cell_background_gdk (), columns->_automation_background_color[mti][cgi]);
	automation_columns[mti][cgi]->add_attribute (automation_cellrenderer->property_foreground_gdk (), columns->_automation_foreground_color[mti][cgi]);

	// Link attributes
	automation_columns[mti][cgi]->add_attribute (automation_cellrenderer->property_attributes (), columns->_automation_attributes[mti][cgi]);

	// Link to editing methods
	automation_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_automation_started), mti, cgi));
	automation_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	automation_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::automation_edited));
	automation_cellrenderer->property_editable () = true;

	ColIdx column = get_columns ().size ();
	append_column (*automation_columns[mti][cgi]);
	col2auto_cgi[mti].insert (IndexBimap::value_type (column, cgi));
	available_automation_columns[mti].insert (column);
	to_col (column)->set_visible (false);
}

void
Grid::setup_automation_delay_column (MtiIdx mti, CgiIdx cgi)
{
	automation_delay_colnums[mti][cgi] = get_columns ().size ();
	automation_delay_columns[mti][cgi] = std::make_unique<AutomationDelayColumn> (columns->automation_delay[mti][cgi], mti, cgi);
	CellRendererText* automation_delay_cellrenderer = dynamic_cast<CellRendererText*> (automation_delay_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attributes
	automation_delay_columns[mti][cgi]->add_attribute (automation_delay_cellrenderer->property_cell_background_gdk (), columns->_automation_delay_background_color[mti][cgi]);
	automation_delay_columns[mti][cgi]->add_attribute (automation_delay_cellrenderer->property_foreground_gdk (), columns->_automation_delay_foreground_color[mti][cgi]);

	// Link attributes
	automation_delay_columns[mti][cgi]->add_attribute (automation_delay_cellrenderer->property_attributes (), columns->_automation_delay_attributes[mti][cgi]);

	// Link to editing methods
	automation_delay_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_automation_delay_started), mti, cgi));
	automation_delay_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	automation_delay_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::automation_delay_edited));
	automation_delay_cellrenderer->property_editable () = true;

	ColIdx column = get_columns ().size ();
	append_column (*automation_delay_columns[mti][cgi]);
	to_col (column)->set_visible (false);
}

void
Grid::setup_automation_separator_column (MtiIdx mti, CgiIdx cgi)
{
	automation_separator_colnums[mti][cgi] = get_columns ().size ();
	automation_separator_columns[mti][cgi] = std::make_unique<TreeViewColumn> ("", columns->_automation_empty[mti][cgi]);

	// Set width
	automation_separator_columns[mti][cgi]->set_min_width (GROUP_SEPARATOR_WIDTH);
	automation_separator_columns[mti][cgi]->set_max_width (GROUP_SEPARATOR_WIDTH);

	append_column (*automation_separator_columns[mti][cgi]);
}

void
Grid::setup_right_separator_column (MtiIdx mti)
{
	right_separator_columns[mti] = std::make_unique<TreeViewColumn> ("", columns->right_separator[mti]);
	CellRenderer* right_separator_cellrenderer = right_separator_columns[mti]->get_first_cell_renderer ();

	// Link to color attributes
	right_separator_columns[mti]->add_attribute (right_separator_cellrenderer->property_cell_background_gdk (), columns->_left_right_separator_background_color[mti]);

	// Set width
	right_separator_columns[mti]->set_min_width (LEFT_RIGHT_SEPARATOR_WIDTH);
	right_separator_columns[mti]->set_max_width (LEFT_RIGHT_SEPARATOR_WIDTH);

	append_column (*right_separator_columns[mti]);
}

void
Grid::setup_track_separator_column (MtiIdx mti)
{
	track_separator_columns[mti] = std::make_unique<TreeViewColumn> ("", columns->track_separator[mti]);

	// Set width
	track_separator_columns[mti]->set_min_width (TRACK_SEPARATOR_WIDTH);
	track_separator_columns[mti]->set_max_width (TRACK_SEPARATOR_WIDTH);

	append_column (*track_separator_columns[mti]);
}

CgiIdx
Grid::to_cgi (const TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	if (!tc)
		return BasePattern::INVALID_CGI;
	return tc->cgi;
}
