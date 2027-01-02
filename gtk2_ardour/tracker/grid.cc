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
#include <ytkmm/entry.h>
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

using namespace Gtk;
using namespace Gtkmm2ext;
using namespace Glib;
using namespace ARDOUR;
using namespace ARDOUR_UI_UTILS;
using namespace PBD;
using namespace Editing;
using namespace Tracker;

const std::string Grid::note_off_str = "===";
const std::string Grid::undisplayable_str = "***";

Grid::Grid (TrackerEditor& te)
	: tracker_editor (te)
	, capacity_tracks (0)
	, pattern (te, te.build_regions_per_track (), true /* connect */)
	, prev_pattern (te, te.build_regions_per_track (), false /* not connect */)
	, current_path (1)			  // NEXT: why 1?
	, current_row_idx (BasePattern::INVALID_ROW)
	, current_col_idx (0)
	, current_col (0)
	, current_mti (-1)
	, previous_tp (0)
	, current_tp (0)
	, current_mri (-1)
	, current_cgi (BasePattern::INVALID_CGI)
	, current_pos (0)
	, current_note_type (TrackerColumn::NoteType::NOTE)
	, current_automation_type (TrackerColumn::AutomationType::AUTOMATION_SEPARATOR)
	, current_is_note_type (true)
	, clock_pos (0)
	, edit_row_idx (BasePattern::INVALID_ROW)
	, edit_col (BasePattern::INVALID_COL)
	, edit_mti (-1)
	, edit_mtp (0)
	, edit_mri (-1)
	, edit_cgi (BasePattern::INVALID_CGI)
	, editing_editable (0)
	, last_keyval (GDK_VoidSymbol)
	, redisplay_grid_connect_call_enabled (true)
	, time_column (nullptr)
	, _last_base (-1)
	, _force_full_redisplay (false)
	, _restore_row_idx (BasePattern::INVALID_ROW)
	, _fresh_rows (false)
	, _preview_row_idx (BasePattern::INVALID_ROW)
	, _subgrid_selector (te)
{
	UIConfiguration::instance().ParameterChanged.connect (sigc::mem_fun (*this, &Grid::parameter_changed));
	UIConfiguration::instance().ColorsChanged.connect (sigc::mem_fun (*this, &Grid::color_changed));
	read_keyboard_layout ();
	read_colors ();

	// The grid and the frozen time view lay their rows out independently, so
	// keep their explicit row height in sync whenever the widget font (and
	// therefore the font metrics) may have changed.
	UIConfiguration::instance ().DPIReset.connect (sigc::mem_fun (*this, &Grid::queue_row_height_sync));
	signal_style_changed ().connect ([this] (const Glib::RefPtr<Gtk::Style>&) { queue_row_height_sync (); });
	time_view.signal_style_changed ().connect ([this] (const Glib::RefPtr<Gtk::Style>&) { queue_row_height_sync (); });
	signal_map ().connect (sigc::mem_fun (*this, &Grid::queue_row_height_sync));
}

Grid::~Grid ()
{
	_redisplay_idle.disconnect ();
	_row_height_idle.disconnect ();
	// Release any notes still held by a row preview, so nothing is left
	// sounding on the instrument.
	end_row_preview ();
	disconnect_clock ();
}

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

	// Optional paint-phase profiling, enabled with ARDOUR_TRACKER_PROFILE.
	// Only used from the GUI thread.
	using ProfileClock = std::chrono::steady_clock;
	using ProfileDuration = ProfileClock::duration;

	struct RedisplayProfileData {
		RedisplayProfileData ()
			: active (false)
			, global (ProfileDuration ())
			, pattern (ProfileDuration ())
			, inter (ProfileDuration ())
			, notes (ProfileDuration ())
			, region_auto (ProfileDuration ())
			, track_auto (ProfileDuration ())
			, tracks (0)
			, regions (0)
			, note_groups (0)
			, notes_count (0)
			, visible_autos (0)
		{}

		bool            active;
		ProfileDuration global;
		ProfileDuration pattern;
		ProfileDuration inter;
		ProfileDuration notes;
		ProfileDuration region_auto;
		ProfileDuration track_auto;
		int             tracks;
		int             regions;
		int             note_groups;
		int             notes_count;
		int             visible_autos;
	};

	RedisplayProfileData redisplay_profile;

	// True while a full redisplay is in progress: every cell is going to be
	// written anyway, so set_cell can skip the compare-before-write.
	bool paint_full = false;

	inline ProfileClock::time_point
	profile_start ()
	{
		return redisplay_profile.active ? ProfileClock::now () : ProfileClock::time_point ();
	}

	inline void
	profile_add (ProfileDuration& duration, const ProfileClock::time_point& start)
	{
		if (redisplay_profile.active) {
			duration += ProfileClock::now () - start;
		}
	}

	// A GtkTreeModel write is expensive: it emits row-changed and makes the
	// view re-examine (and typically redraw) the row.  A redisplay rewrites
	// far more cells than it actually changes - a full one rewrites all of
	// them - so compare first and skip the write when nothing moved.
	inline void
	set_cell (Gtk::TreeModel::Row& row, const Gtk::TreeModelColumn<std::string>& col, const std::string& value)
	{
		if (paint_full || row.get_value (col) != value) {
			row.set_value (col, value);
		}
	}

	inline void
	set_cell (Gtk::TreeModel::Row& row, const Gtk::TreeModelColumn<std::string>& col, const char* value)
	{
		set_cell (row, col, std::string (value));
	}
}

Grid::GridModelColumns::GridModelColumns ()
{
	add (_background_color);
	add (_time_background_color);
	add (time);
}

void
Grid::GridModelColumns::ensure_tracks (size_t ntracks, size_t nnotes, size_t nauto)
{
	ensure_size (region_name, ntracks);

	ensure_size_2d (note_name, ntracks, nnotes);
	ensure_size_2d (_note_background_color, ntracks, nnotes);
	ensure_size_2d (_note_foreground_color, ntracks, nnotes);
	ensure_size_2d (channel, ntracks, nnotes);
	ensure_size_2d (_channel_background_color, ntracks, nnotes);
	ensure_size_2d (_channel_foreground_color, ntracks, nnotes);
	ensure_size_2d (_channel_attributes, ntracks, nnotes);
	ensure_size_2d (velocity, ntracks, nnotes);
	ensure_size_2d (_velocity_background_color, ntracks, nnotes);
	ensure_size_2d (_velocity_foreground_color, ntracks, nnotes);
	ensure_size_2d (_velocity_attributes, ntracks, nnotes);
	ensure_size_2d (_velocity_alignment, ntracks, nnotes);
	ensure_size_2d (delay, ntracks, nnotes);
	ensure_size_2d (_delay_background_color, ntracks, nnotes);
	ensure_size_2d (_delay_foreground_color, ntracks, nnotes);
	ensure_size_2d (_delay_attributes, ntracks, nnotes);
	ensure_size_2d (_note_empty, ntracks, nnotes);

	ensure_size_2d (automation, ntracks, nauto);
	ensure_size_2d (_automation_background_color, ntracks, nauto);
	ensure_size_2d (_automation_foreground_color, ntracks, nauto);
	ensure_size_2d (_automation_attributes, ntracks, nauto);
	ensure_size_2d (automation_delay, ntracks, nauto);
	ensure_size_2d (_automation_delay_background_color, ntracks, nauto);
	ensure_size_2d (_automation_delay_foreground_color, ntracks, nauto);
	ensure_size_2d (_automation_delay_attributes, ntracks, nauto);
	ensure_size_2d (_automation_empty, ntracks, nauto);

	ensure_size (track_separator, ntracks);
}

void
Grid::GridModelColumns::add_all_columns (size_t ntracks, size_t nnotes, size_t nauto)
{
	// The three global columns (_background_color, _time_background_color
	// and time) are already registered by the GridModelColumns constructor,
	// so only the per-track columns are registered here.

	for (size_t mti = 0; mti < ntracks; mti++) {
		add (region_name[mti]);

		for (size_t cgi = 0; cgi < nnotes; cgi++) {
			add (note_name[mti][cgi]);
			add (_note_background_color[mti][cgi]);
			add (_note_foreground_color[mti][cgi]);
			add (channel[mti][cgi]);
			add (_channel_background_color[mti][cgi]);
			add (_channel_foreground_color[mti][cgi]);
			add (_channel_attributes[mti][cgi]);
			add (velocity[mti][cgi]);
			add (_velocity_background_color[mti][cgi]);
			add (_velocity_foreground_color[mti][cgi]);
			add (_velocity_attributes[mti][cgi]);
			add (_velocity_alignment[mti][cgi]);
			add (delay[mti][cgi]);
			add (_delay_background_color[mti][cgi]);
			add (_delay_foreground_color[mti][cgi]);
			add (_delay_attributes[mti][cgi]);
			add (_note_empty[mti][cgi]);
		}

		for (size_t cgi = 0; cgi < nauto; cgi++) {
			add (automation[mti][cgi]);
			add (_automation_background_color[mti][cgi]);
			add (_automation_foreground_color[mti][cgi]);
			add (_automation_attributes[mti][cgi]);
			add (automation_delay[mti][cgi]);
			add (_automation_delay_background_color[mti][cgi]);
			add (_automation_delay_foreground_color[mti][cgi]);
			add (_automation_delay_attributes[mti][cgi]);
			add (_automation_empty[mti][cgi]);
		}

		add (track_separator[mti]);
	}
}

void
Grid::connect_clock ()
{
	// Connect to clock to follow current row
	clock_connection = ARDOUR_UI::Clock.connect (sigc::mem_fun (*this, &Grid::follow_playhead));
}

void
Grid::disconnect_clock ()
{
	// Disconnect from clock to unfollow current row
	clock_connection.disconnect ();
}

void
Grid::set_col_title (Gtk::TreeViewColumn* col, const std::string& title, const std::string& tooltip)
{
	Gtk::Label* l = Gtk::manage (new Label (title));
	ArdourWidgets::set_tooltip (*l, tooltip);
	col->set_widget (*l);
	l->show ();
}

int
Grid::select_available_automation_column (int mti)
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
	int column = *it;
	available_automation_columns[mti].erase (it);

	return column;
}

int
Grid::add_main_automation_column (int mti, const Evoral::Parameter& param)
{
	// Select the next available column
	int column = select_available_automation_column (mti);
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

int
Grid::add_midi_automation_column (int mti, const Evoral::Parameter& param)
{
	// Insert the corresponding automation control (and connect to the grid if
	// not already there)
	PBD::ID id (0); // id of MIDI is assumed to be 0
	pattern.insert (mti, id, param);

	// Select the next available column
	int column = select_available_automation_column (mti);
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
int
Grid::add_processor_automation_column (int mti, ProcessorPtr processor, const Evoral::Parameter& param)
{
	const IDParameter id_param (processor->id (), param);
	IndexParamBimap::right_const_iterator existing = col2params[mti].right.find (id_param);
	if (existing != col2params[mti].right.end ()) {
		return existing->second;
	}

	const int column = select_available_automation_column (mti);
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
Grid::remove_missing_processor_automations (TrackPtr track)
{
	if (!track) {
		return;
	}

	const PBD::ID track_id = track->id ();

	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (pattern.tps[mti]->track != track) {
			continue;
		}

		for (IndexParamBimap::left_iterator it = col2params[mti].left.begin ();
		     it != col2params[mti].left.end ();) {
			const int column = it->first;
			const IDParameter id_param = it->second;

			if (id_param.first == 0) {
				++it;
				continue;
			}

			ProcessorPtr processor = track->processor_by_id (id_param.first);
			if (processor && processor->display_to_user ()) {
				++it;
				continue;
			}

			int cgi = -1;
			IndexBimap::left_const_iterator cac_it =
				col2auto_cgi[mti].left.find (column);
			if (cac_it != col2auto_cgi[mti].left.end ()) {
				cgi = cac_it->second;
			}

			visible_automation_columns.erase (column);
			available_automation_columns[mti].insert (column);

			TrackCgiParamMap::iterator saved_cgi_it =
				_track_cgi_to_param.find (track_id);
			if (saved_cgi_it != _track_cgi_to_param.end () && cgi >= 0) {
				saved_cgi_it->second.erase (cgi);
			}

			TrackParamSetMap::iterator saved_params_it =
				_track_visible_params.find (track_id);
			if (saved_params_it != _track_visible_params.end ()) {
				saved_params_it->second.erase (id_param);
			}

			if (cgi >= 0 && (size_t) cgi < automation_colnums[mti].size ()) {
				if (Gtk::TreeViewColumn* col = to_col (automation_colnum (mti, cgi))) {
					col->set_visible (false);
				}
			}
			if (cgi >= 0 && (size_t) cgi < automation_delay_colnums[mti].size ()) {
				if (Gtk::TreeViewColumn* col = to_col (automation_delay_colnum (mti, cgi))) {
					col->set_visible (false);
				}
			}
			if (cgi >= 0 && (size_t) cgi < automation_separator_colnums[mti].size ()) {
				if (Gtk::TreeViewColumn* col = to_col (automation_separator_colnum (mti, cgi))) {
					col->set_visible (false);
				}
			}

			IndexParamBimap::left_iterator erase_it = it++;
			col2params[mti].left.erase (erase_it);
		}
	}
}

void
Grid::change_all_channel_tracks_visibility (int mti, bool yn, const Evoral::Parameter& param)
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
Grid::update_automation_column_visibility (int mti, const IDParameter& id_param)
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
	int column = (it == col2params[mti].right.end ()) || (it->second == 0) ?
		add_midi_automation_column (mti, id_param.second) : it->second;

	// Still no column available, skip
	if (column == 0) {
		return;
	}

	set_automation_column_visible (mti, id_param, column, showit);

	/* now trigger a redisplay */
	redisplay_grid_direct_call ();
}

bool
Grid::is_automation_visible (int mti, const IDParameter& id_param) const
{
	IndexParamBimap::right_const_iterator it = col2params[mti].right.find (id_param);
	return it != col2params[mti].right.end () &&
		visible_automation_columns.find (it->second) != visible_automation_columns.end ();
}

void
Grid::set_automation_column_visible (int mti, const IDParameter& id_param, int column, bool showit)
{
	if (showit) {
		visible_automation_columns.insert (column);
	} else {
		visible_automation_columns.erase (column);
	}
	set_param_enabled (mti, id_param, showit);
}

bool
Grid::has_visible_automation (int mti) const
{
	for (IndexParamBimap::left_const_iterator it = col2params[mti].left.begin (); it != col2params[mti].left.end (); ++it) {
		if (it->first != 0 && TrackerUtils::is_in (it->first, visible_automation_columns)) {
			return true;
		}
	}
	return false;
}

bool
Grid::is_main_column_visible (int column) const
{
	return visible_automation_columns.find (column) != visible_automation_columns.end ();
}

bool
Grid::is_gain_visible (int mti) const
{
	return is_main_column_visible (gain_columns[mti]);
};

bool
Grid::is_trim_visible (int mti) const
{
	return is_main_column_visible (trim_columns[mti]);
};

bool
Grid::is_mute_visible (int mti) const
{
	return is_main_column_visible (mute_columns[mti]);
};

bool
Grid::is_pan_visible (int mti) const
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
Grid::update_main_automation_column_visibility (int mti, Gtk::CheckMenuItem* item, std::vector<int>& columns, const Evoral::Parameter& param)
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
Grid::update_gain_column_visibility (int mti)
{
	update_main_automation_column_visibility (mti,
	                                          tracker_editor.grid_header->track_headers[mti]->track_toolbar->gain_automation_item,
	                                          gain_columns, Evoral::Parameter (GainAutomation));
}

void
Grid::update_trim_column_visibility (int mti)
{
	update_main_automation_column_visibility (mti,
	                                          tracker_editor.grid_header->track_headers[mti]->track_toolbar->trim_automation_item,
	                                          trim_columns, Evoral::Parameter (TrimAutomation));
}

void
Grid::update_mute_column_visibility (int mti)
{
	update_main_automation_column_visibility (mti,
	                                          tracker_editor.grid_header->track_headers[mti]->track_toolbar->mute_automation_item,
	                                          mute_columns, Evoral::Parameter (MuteAutomation));
}

void
Grid::update_pan_columns_visibility (int mti)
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

void
Grid::redisplay_visible_note ()
{
	if (!tracker_editor.grid_header || tracker_editor.grid_header->track_headers.empty ()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size () && mti < tracker_editor.grid_header->track_headers.size (); mti++) {
		for (size_t cgi = 0; cgi < note_colnums[mti].size (); cgi++) {
			bool visible = pattern.tps[mti]->enabled
				&& pattern.tps[mti]->is_midi_track_pattern ()
				&& cgi < pattern.tps[mti]->midi_track_pattern ()->get_ntracks ()
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->visible_note;
			to_col (note_colnum (mti, cgi))->set_visible (visible);
		}
		if (tracker_editor.grid_header->track_headers[mti]->track_toolbar->is_midi_track_toolbar ()) {
			tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->update_visible_note_button ();
		}
	}

	// Keep the window width to its minimum
	tracker_editor.resize_width ();

	// Align track toolbar (deferred so that column widths queried
	// during align() reflect the post-visibility-change layout of the
	// Grid, rather than the stale widths returned immediately after
	// set_visible()).
	tracker_editor.grid_header->align_deferred ();
}

int
Grid::note_colnum (int mti, int cgi) const
{
	return note_colnums[mti][cgi];
}

void
Grid::redisplay_visible_channel ()
{
	if (!tracker_editor.grid_header || !tracker_editor.grid_header->track_headers.size()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size () && mti < tracker_editor.grid_header->track_headers.size (); mti++) {
		for (size_t cgi = 0; cgi < note_channel_colnums[mti].size (); cgi++) {
			bool visible = pattern.tps[mti]->enabled
				&& pattern.tps[mti]->is_midi_track_pattern ()
				&& cgi < pattern.tps[mti]->midi_track_pattern ()->get_ntracks ()
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->visible_note
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->visible_channel;
			to_col (note_channel_colnum (mti, cgi))->set_visible (visible);
		}
		if (tracker_editor.grid_header->track_headers[mti]->track_toolbar->is_midi_track_toolbar ()) {
			tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->update_visible_channel_button ();
		}
	}

	// Keep the window width to its minimum
	tracker_editor.resize_width ();

	// Align track toolbar (deferred; see redisplay_visible_note).
	tracker_editor.grid_header->align_deferred ();
}

int
Grid::note_channel_colnum (int mti, int cgi) const
{
	return note_channel_colnums[mti][cgi];
}

void
Grid::redisplay_visible_velocity ()
{
	if (!tracker_editor.grid_header || !tracker_editor.grid_header->track_headers.size()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size () && mti < tracker_editor.grid_header->track_headers.size (); mti++) {
		for (size_t cgi = 0; cgi < note_velocity_colnums[mti].size (); cgi++) {
			bool visible = pattern.tps[mti]->enabled
				&& pattern.tps[mti]->is_midi_track_pattern ()
				&& cgi < pattern.tps[mti]->midi_track_pattern ()->get_ntracks ()
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->visible_note
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->visible_velocity;
			to_col (note_velocity_colnum (mti, cgi))->set_visible (visible);
		}
		if (tracker_editor.grid_header->track_headers[mti]->track_toolbar->is_midi_track_toolbar ()) {
			tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->update_visible_velocity_button ();
		}
	}

	// Keep the window width to its minimum
	tracker_editor.resize_width ();

	// Align track toolbar (deferred; see redisplay_visible_note).
	tracker_editor.grid_header->align_deferred ();
}

int
Grid::note_velocity_colnum (int mti, int cgi) const
{
	return note_velocity_colnums[mti][cgi];
}

void
Grid::redisplay_visible_delay ()
{
	if (!tracker_editor.grid_header || !tracker_editor.grid_header->track_headers.size()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size () && mti < tracker_editor.grid_header->track_headers.size (); mti++) {
		for (size_t cgi = 0; cgi < note_delay_colnums[mti].size (); cgi++) {
			bool visible = pattern.tps[mti]->enabled
				&& pattern.tps[mti]->is_midi_track_pattern ()
				&& cgi < pattern.tps[mti]->midi_track_pattern ()->get_ntracks ()
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->visible_note
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->visible_delay;
			to_col (note_delay_colnum (mti, cgi))->set_visible (visible);
		}
		tracker_editor.grid_header->track_headers[mti]->track_toolbar->update_visible_delay_button ();
	}
	// Do the same for automations
	redisplay_visible_automation_delay ();

	// Keep the window width to its minimum
	tracker_editor.resize_width ();

	// Align track toolbar (deferred; see redisplay_visible_note).
	tracker_editor.grid_header->align_deferred ();
}

int
Grid::note_delay_colnum (int mti, int cgi) const
{
	return note_delay_colnums[mti][cgi];
}

void
Grid::redisplay_visible_note_separator ()
{
	if (!tracker_editor.grid_header || !tracker_editor.grid_header->track_headers.size()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti >= tracker_editor.grid_header->track_headers.size()) {
			break;
		}
		for (size_t cgi = 0; cgi < note_separator_colnums[mti].size (); cgi++) {
			bool visible = false;
			if (pattern.tps[mti]->enabled && pattern.tps[mti]->is_midi_track_pattern ()) {
				bool hva = has_visible_automation (mti);
				size_t ntracks = pattern.tps[mti]->midi_track_pattern ()->get_ntracks ();
				bool visible_note = tracker_editor.grid_header->track_headers[mti]->track_toolbar->midi_track_toolbar ()->visible_note && 0 < ntracks;
				visible = visible_note && (cgi < ntracks - (hva ? 0 : 1));
			}
			to_col (note_separator_colnum (mti, cgi))->set_visible (visible);
		}
	}

	// Keep the window width to its minimum
	tracker_editor.resize_width ();
}

int
Grid::note_separator_colnum (int mti, int cgi) const
{
	return note_separator_colnums[mti][cgi];
}

void
Grid::redisplay_visible_automation ()
{
	if (!tracker_editor.grid_header || !tracker_editor.grid_header->track_headers.size()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti >= tracker_editor.grid_header->track_headers.size()) {
			break;
		}
		for (IndexParamBimap::left_const_iterator it = col2params[mti].left.begin (); it != col2params[mti].left.end (); ++it) {
			if (it->first == 0) {
				continue;
			}
			IndexBimap::left_const_iterator cac_it = col2auto_cgi[mti].left.find (it->first);
			if (cac_it == col2auto_cgi[mti].left.end ()) {
				continue;
			}
			int cgi = cac_it->second;
			int col = automation_colnum (mti, cgi);
			bool visible = pattern.tps[mti]->enabled && TrackerUtils::is_in (col, visible_automation_columns);
			to_col (col)->set_visible (visible);
		}
		for (size_t cgi = 0; cgi < automation_colnums[mti].size (); cgi++) {
			if (col2auto_cgi[mti].left.find (automation_colnums[mti][cgi]) == col2auto_cgi[mti].left.end ()) {
				to_col (automation_colnum (mti, cgi))->set_visible (false);
			}
		}
	}
	redisplay_visible_automation_delay ();

	// Keep the window width to its minimum
	tracker_editor.resize_width ();
}

int
Grid::automation_colnum (int mti, int cgi) const
{
	return automation_colnums[mti][cgi];
}

void
Grid::redisplay_visible_automation_delay ()
{
	if (!tracker_editor.grid_header || !tracker_editor.grid_header->track_headers.size()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti >= tracker_editor.grid_header->track_headers.size()) {
			break;
		}
		for (IndexParamBimap::left_const_iterator it = col2params[mti].left.begin (); it != col2params[mti].left.end (); ++it) {
			if (it->first == 0) {
				continue;
			}
			IndexBimap::left_const_iterator cac_it = col2auto_cgi[mti].left.find (it->first);
			if (cac_it == col2auto_cgi[mti].left.end ()) {
				continue;
			}
			int cgi = cac_it->second;
			int col = automation_delay_colnum (mti, cgi);
			bool visible = pattern.tps[mti]->enabled
				&& tracker_editor.grid_header->track_headers[mti]->track_toolbar->visible_delay
				&& TrackerUtils::is_in (automation_colnums[mti][cgi], visible_automation_columns);
			to_col (col)->set_visible (visible);
		}
		for (size_t cgi = 0; cgi < automation_delay_colnums[mti].size (); cgi++) {
			if (col2auto_cgi[mti].left.find (automation_colnums[mti][cgi]) == col2auto_cgi[mti].left.end ()) {
				to_col (automation_delay_colnum (mti, cgi))->set_visible (false);
			}
		}
	}

	// Keep the window width to its minimum
	tracker_editor.resize_width ();

	// Align track toolbar (deferred; see redisplay_visible_note).
	tracker_editor.grid_header->align_deferred ();
}

int
Grid::automation_delay_colnum (int mti, int cgi) const
{
	return automation_delay_colnums[mti][cgi];
}

void
Grid::redisplay_visible_automation_separator ()
{
	if (!tracker_editor.grid_header || !tracker_editor.grid_header->track_headers.size()) {
		return;
	}

	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti >= tracker_editor.grid_header->track_headers.size()) {
			break;
		}
		int greatest_visible_col = 0;
		for (size_t cgi = 0; cgi < automation_separator_colnums[mti].size (); cgi++) {
			int col = automation_separator_colnum (mti, cgi);
			bool visible = pattern.tps[mti]->enabled && TrackerUtils::is_in (automation_colnums[mti][cgi], visible_automation_columns);
			if (visible) {
				greatest_visible_col = std::max (greatest_visible_col, col);
			}
			to_col (col)->set_visible (visible);
		}
		if (0 < greatest_visible_col) {
			to_col (greatest_visible_col)->set_visible (false);
		}
	}

	// Keep the window width to its minimum
	tracker_editor.resize_width ();
}

int
Grid::automation_separator_colnum (int mti, int cgi) const
{
	return automation_separator_colnums[mti][cgi];
}

bool
Grid::is_hex () const
{
	return base () == 16;
}

int
Grid::base () const
{
	return tracker_editor.main_toolbar.hex () ? 16 : 10;
}

int
Grid::precision () const
{
	return tracker_editor.main_toolbar.precision;
}

void
Grid::init_columns ()
{
	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti < region_name_columns.size ()) {
			continue;
		}

		region_name_columns.push_back (nullptr);
		note_columns.emplace_back ();
		channel_columns.emplace_back ();
		velocity_columns.emplace_back ();
		delay_columns.emplace_back ();
		note_separator_columns.emplace_back ();
		automation_columns.emplace_back ();
		automation_delay_columns.emplace_back ();
		automation_separator_columns.emplace_back ();
		right_padding_columns.push_back (nullptr);
		track_separator_columns.push_back (nullptr);
	}
}

bool
Grid::ensure_schema ()
{
	if (editing_editable) {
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

	// Rebuild when the track set or order changed, even if the total number
	// of tracks and the capacities are unchanged.
	if (req_tracks != _schema_tracks.size ()) {
		need_rebuild = true;
	}
	for (size_t mti = 0; mti < req_tracks && !need_rebuild; mti++) {
		if (mti >= _schema_tracks.size () ||
		    _schema_tracks[mti] != pattern.tps[mti]->track) {
			need_rebuild = true;
		}
	}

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
	int saved_row_idx = current_row_idx;
	TrackerColumn::NoteType saved_note_type = current_note_type;
	TrackerColumn::AutomationType saved_auto_type = current_automation_type;
	bool saved_is_note = current_is_note_type;
	int saved_mti = current_mti;
	int saved_cgi = current_cgi;

	if (saved_row_idx != BasePattern::INVALID_ROW) {
		_restore_row_idx = saved_row_idx;
	}

	// Preserve automation parameter assignments and visibility keyed by track,
	// not by mti: the track order may change when the Editor order changes.
	const size_t old_ntracks = _schema_tracks.size ();

	TrackPtr saved_track;
	if (saved_mti >= 0 && saved_mti < (int)_schema_tracks.size ()) {
		saved_track = _schema_tracks[saved_mti];
	}

	// Capture the current state for the tracks still in the schema.  Hidden
	// tracks are not in _schema_tracks, so their entries remain untouched in
	// the persistent maps below and are restored when they are shown again.
	for (size_t old_mti = 0; old_mti < old_ntracks; ++old_mti) {
		TrackPtr track = _schema_tracks[old_mti];
		if (!track) {
			continue;
		}
		const PBD::ID track_id = track->id ();
		_track_cgi_to_param.erase (track_id);
		_track_visible_params.erase (track_id);
		_track_pan_params.erase (track_id);
	}

	// Preserve automation parameter assignments by cgi. Column indices will
	// change after rebuild, but cgi (schema position) stays the same.
	for (size_t old_mti = 0; old_mti < old_ntracks; ++old_mti) {
		TrackPtr track = _schema_tracks[old_mti];
		if (!track) {
			continue;
		}

		const PBD::ID track_id = track->id ();

		if (old_mti < col2params.size () && old_mti < col2auto_cgi.size ()) {
			for (IndexParamBimap::left_const_iterator it = col2params[old_mti].left.begin ();
			     it != col2params[old_mti].left.end (); ++it) {
				if (it->first == 0) {
					continue;
				}
				IndexBimap::left_const_iterator cac_it = col2auto_cgi[old_mti].left.find (it->first);
				if (cac_it != col2auto_cgi[old_mti].left.end ()) {
					_track_cgi_to_param[track_id].insert (std::make_pair (cac_it->second, it->second));
				}
			}
		}
	}

	// Preserve visibility state per parameter.
	std::set<int> saved_visible_automation_columns = visible_automation_columns;
	for (size_t old_mti = 0; old_mti < old_ntracks; ++old_mti) {
		TrackPtr track = _schema_tracks[old_mti];
		if (!track) {
			continue;
		}

		const PBD::ID track_id = track->id ();

		if (old_mti < gain_columns.size () && gain_columns[old_mti] != 0 &&
		    saved_visible_automation_columns.find (gain_columns[old_mti]) != saved_visible_automation_columns.end ()) {
			_track_visible_params[track_id].insert (IDParameter (PBD::ID (0), Evoral::Parameter (GainAutomation)));
		}
		if (old_mti < trim_columns.size () && trim_columns[old_mti] != 0 &&
		    saved_visible_automation_columns.find (trim_columns[old_mti]) != saved_visible_automation_columns.end ()) {
			_track_visible_params[track_id].insert (IDParameter (PBD::ID (0), Evoral::Parameter (TrimAutomation)));
		}
		if (old_mti < mute_columns.size () && mute_columns[old_mti] != 0 &&
		    saved_visible_automation_columns.find (mute_columns[old_mti]) != saved_visible_automation_columns.end ()) {
			_track_visible_params[track_id].insert (IDParameter (PBD::ID (0), Evoral::Parameter (MuteAutomation)));
		}
		if (old_mti < pan_columns.size () && old_mti < col2params.size ()) {
			for (std::vector<int>::const_iterator it = pan_columns[old_mti].begin (); it != pan_columns[old_mti].end (); ++it) {
				IndexParamBimap::left_const_iterator cp_it = col2params[old_mti].left.find (*it);
				if (cp_it != col2params[old_mti].left.end ()) {
					_track_pan_params[track_id].push_back (cp_it->second);
					if (saved_visible_automation_columns.find (*it) != saved_visible_automation_columns.end ()) {
						_track_visible_params[track_id].insert (cp_it->second);
					}
				}
			}
		}
		if (old_mti < col2params.size ()) {
			for (IndexParamBimap::left_const_iterator it = col2params[old_mti].left.begin ();
			     it != col2params[old_mti].left.end (); ++it) {
				if (it->first != 0 &&
				    saved_visible_automation_columns.find (it->first) != saved_visible_automation_columns.end ()) {
					_track_visible_params[track_id].insert (it->second);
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
	region_name_columns.clear ();
	note_columns.clear ();
	channel_columns.clear ();
	velocity_columns.clear ();
	delay_columns.clear ();
	note_separator_columns.clear ();
	automation_columns.clear ();
	automation_delay_columns.clear ();
	automation_separator_columns.clear ();
	right_padding_columns.clear ();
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
		size_t req_auto = 0;
		TrackCgiParamMap::const_iterator saved_it =
			_track_cgi_to_param.find (pattern.tps[mti]->track->id ());
		if (saved_it != _track_cgi_to_param.end ()) {
			req_auto = saved_it->second.size ();
		}
		nnotes = std::max (nnotes, req_notes);
		nauto = std::max (nauto, req_auto);
	}
	nnotes = grow_chunk (nnotes);
	nauto = grow_chunk (std::max (nauto, nauto_hint));

	capacity_tracks = ntracks;
	capacity_note_tracks.assign (ntracks, nnotes);
	capacity_automation_tracks.assign (ntracks, nauto);

	_schema_tracks.resize (ntracks);
	for (size_t mti = 0; mti < ntracks; mti++) {
		_schema_tracks[mti] = pattern.tps[mti]->track;
	}

	// Re-create widget containers pre-sized to the new capacities so that
	// setup_data_columns() can assign by index ([mti][cgi] = ...).
	for (size_t mti = 0; mti < ntracks; mti++) {
		region_name_columns.push_back (nullptr);
		note_columns.emplace_back (nnotes);
		channel_columns.emplace_back (nnotes);
		velocity_columns.emplace_back (nnotes);
		delay_columns.emplace_back (nnotes);
		note_separator_columns.emplace_back (nnotes);
		automation_columns.emplace_back (nauto);
		automation_delay_columns.emplace_back (nauto);
		automation_separator_columns.emplace_back (nauto);
		right_padding_columns.push_back (nullptr);
		track_separator_columns.push_back (nullptr);
	}

	// Drop the old model and column record.
	columns.reset ();
	model.clear ();

	// The old model rows are gone, so the cached current_row is now a stale
	// TreeModel::Row referencing freed storage.  Invalidate current_row_idx so
	// that redisplay_row_background()/unset_underline_current_step_edit_cell()
	// bail out via their INVALID_ROW guards instead of dereferencing it.
	// Likewise, current_col points into the old TreeViewColumn set which is
	// about to be deleted: clear it so that a cursor with no restorable row
	// cannot leave a dangling column pointer behind.  The code below restores
	// the column if the saved logical cursor position is still valid.
	current_row = Gtk::TreeModel::Row ();
	current_row_idx = BasePattern::INVALID_ROW;
	current_col = 0;
	current_col_idx = BasePattern::INVALID_COL;
	current_mti = -1;
	current_cgi = BasePattern::INVALID_CGI;
	current_note_type = TrackerColumn::NoteType::NOTE;
	current_automation_type = TrackerColumn::AutomationType::AUTOMATION_SEPARATOR;
	current_is_note_type = true;

	// Create fresh model columns with the new capacities.
	columns.reset (new GridModelColumns ());
	columns->ensure_tracks (ntracks, nnotes, nauto);
	columns->add_all_columns (ntracks, nnotes, nauto);

	// Create model and columns.
	model = ListStore::create (*columns);
	_fresh_rows = true;
	set_models ();

	// The model rows were just dropped: the per-track separator colour cache is
	// no longer used.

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
		TrackCgiParamMap::const_iterator saved_it =
			_track_cgi_to_param.find (pattern.tps[mti]->track->id ());
		if (saved_it == _track_cgi_to_param.end ()) {
			continue;
		}
		for (std::map<int, IDParameter>::const_iterator it = saved_it->second.begin ();
		     it != saved_it->second.end (); ++it) {
			int cgi = it->first;
			const IDParameter& id_param = it->second;
			if (cgi < 0 || cgi >= (int)automation_colnums[mti].size ()) {
				continue;
			}
			if (id_param.first != 0) {
				ProcessorPtr processor = pattern.tps[mti]->track->processor_by_id (id_param.first);
				if (!processor || !processor->display_to_user ()) {
					continue;
				}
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
		TrackParamVectorMap::const_iterator saved_it =
			_track_pan_params.find (pattern.tps[mti]->track->id ());
		if (saved_it == _track_pan_params.end ()) {
			continue;
		}
		for (std::vector<IDParameter>::const_iterator it = saved_it->second.begin ();
		     it != saved_it->second.end (); ++it) {
			IndexParamBimap::right_const_iterator cp_it = col2params[mti].right.find (*it);
			if (cp_it != col2params[mti].right.end ()) {
				pan_columns[mti].push_back (cp_it->second);
			}
		}
	}

	// Restore visibility using the preserved parameter set.
	for (size_t mti = 0; mti < ntracks; mti++) {
		TrackParamSetMap::const_iterator saved_it =
			_track_visible_params.find (pattern.tps[mti]->track->id ());
		if (saved_it == _track_visible_params.end ()) {
			continue;
		}
		for (std::set<IDParameter>::const_iterator it = saved_it->second.begin ();
		     it != saved_it->second.end (); ++it) {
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
	redisplay_track_separator_columns ();

	// Map the saved cursor track back to its new mti, if it is still visible.
	saved_mti = -1;
	if (saved_track) {
		for (size_t mti = 0; mti < ntracks; mti++) {
			if (pattern.tps[mti]->track == saved_track) {
				saved_mti = (int)mti;
				break;
			}
		}
	}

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
			current_col = col;
			current_col_idx = to_col_index (col);
			current_mti = saved_mti;
			current_cgi = saved_cgi;
			current_note_type = saved_note_type;
			current_automation_type = saved_auto_type;
			current_is_note_type = saved_is_note;
			if (saved_mti >= 0 && saved_mti < (int)pattern.tps.size ()) {
				current_tp = pattern.tps[saved_mti].get ();
			}
		} else {
			current_col = 0;
			current_col_idx = BasePattern::INVALID_COL;
		}
	}

	// Thaw the window frozen at the top of rebuild_schema().
	if (window) {
		window->thaw_updates ();
	}

	// A schema rebuild replaces the model and all columns. Make sure both tree
	// views are laid out and repainted even if no external scroll/resize event
	// happens afterwards.
	queue_resize ();
	time_view.queue_resize ();
	queue_draw ();
	time_view.queue_draw ();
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
		if (cols[i]->get_visible () && is_editable (cols[i]) && is_cell_defined (current_path, cols[i])) {
			return cols[i];
		}
	}

	return nullptr;
}

void
Grid::setup ()
{
	pattern.setup (tracker_editor.build_regions_per_track ());

	// Setup previous pattern in order to instantiate its tracks in
	// memory. However prev_pattern will never be updated, and only serve as
	// buffer to calculate phenomenal differences with the current (updated)
	// pattern.
	prev_pattern.setup (tracker_editor.build_regions_per_track ());
	init_columns ();
	bool schema_rebuilt = ensure_schema ();
	init_model ();
	if (!schema_rebuilt) {
		setup_time_column ();
		setup_data_columns ();
	}

	// A new region selection resets the tracker visibility tree, so drop the
	// automation state preserved for tracks that are not in the new pattern.
	// Within a single tracker session, hiding and showing a track keeps it in
	// this set and therefore keeps its column assignments and visibility.
	std::set<PBD::ID> live_track_ids;
	for (auto const& tp : pattern.tps) {
		if (tp->track) {
			live_track_ids.insert (tp->track->id ());
		}
	}
	for (TrackCgiParamMap::iterator it = _track_cgi_to_param.begin ();
	     it != _track_cgi_to_param.end (); ) {
		if (live_track_ids.find (it->first) == live_track_ids.end ()) {
			it = _track_cgi_to_param.erase (it);
		} else {
			++it;
		}
	}
	for (TrackParamSetMap::iterator it = _track_visible_params.begin ();
	     it != _track_visible_params.end (); ) {
		if (live_track_ids.find (it->first) == live_track_ids.end ()) {
			it = _track_visible_params.erase (it);
		} else {
			++it;
		}
	}
	for (TrackParamVectorMap::iterator it = _track_pan_params.begin ();
	     it != _track_pan_params.end (); ) {
		if (live_track_ids.find (it->first) == live_track_ids.end ()) {
			it = _track_pan_params.erase (it);
		} else {
			++it;
		}
	}

	// setup() is also called when the tracker is reopened on another region
	// selection.  The model still holds the previous selection's rows and
	// prev_pattern has just been re-setup with the new selection, so it is no
	// longer a snapshot of what is displayed.  Force the next redisplay to
	// rebuild every row instead of trusting a (possibly partial) phenomenal
	// diff - and in particular when ensure_schema() above just created an
	// empty model.
	_force_full_redisplay = true;

	connect_events ();
	connect_tooltips ();
	setup_tree_view ();

	show ();
}

void
Grid::refresh_structure (const TrackRegionsMap& regions_per_track)
{
	pattern.setup (regions_per_track);
	prev_pattern.setup (regions_per_track);

	init_columns ();
	bool schema_rebuilt = ensure_schema ();
	init_model ();
	if (!schema_rebuilt) {
		setup_time_column ();
		setup_data_columns ();
	}

	_force_full_redisplay = true;
	redisplay_grid_direct_call ();

	// The tree may have rebuilt the model/columns and the track headers while
	// the window was frozen. Schedule an explicit layout/paint of both views
	// and the header, otherwise they can remain blank until the next scroll.
	queue_resize ();
	time_view.queue_resize ();
	queue_draw ();
	time_view.queue_draw ();
	if (tracker_editor.grid_header) {
		tracker_editor.grid_header->queue_redraw ();
	}
}

void
Grid::forget_track (TrackPtr track)
{
	if (!track) {
		return;
	}

	const PBD::ID id = track->id ();
	_track_cgi_to_param.erase (id);
	_track_visible_params.erase (id);
	_track_pan_params.erase (id);
	pattern.forget_track (track);
}

void
Grid::read_keyboard_layout ()
{
	PianoKeyBindings::Layout layout = PianoKeyBindings::layout (UIConfiguration::instance().get_vkeybd_layout ());
	_keyboard_layout.set_layout (layout);
}

void
Grid::read_colors ()
{
	auto read_color = [] (Gtkmm2ext::Color& color, std::string& str, const char* name) {
		color = UIConfiguration::instance ().color (name);
		str = TrackerUtils::color_to_string (color);
	};

	read_color (gtk_bases_color, gtk_bases_color_str, "gtk_bases");
	read_color (beat_background_color, beat_background_color_str, "tracker editor: beat background");
	read_color (bar_background_color, bar_background_color_str, "tracker editor: bar background");
	read_color (background_color, background_color_str, "tracker editor: background");
	read_color (active_foreground_color, active_foreground_color_str, "tracker editor: active foreground");
	read_color (passive_foreground_color, passive_foreground_color_str, "tracker editor: passive foreground");
	read_color (cursor_color, cursor_color_str, "tracker editor: cursor");
	read_color (current_row_color, current_row_color_str, "tracker editor: current row");
	read_color (current_edit_row_color, current_edit_row_color_str, "tracker editor: current edit row");
	read_color (selection_color, selection_color_str, "tracker editor: selection");

	/* The colour the auditioned row is painted with.  Themes shipped with
	 * Ardour define it as "tracker editor: preview row"; a user-customized
	 * colour file written before that alias existed does not, in which case
	 * fall back to orange instead of UIConfiguration's random colour for
	 * unknown names.
	 */
	bool preview_row_color_missing = false;
	preview_row_color = UIConfiguration::instance ().color ("tracker editor: preview row", &preview_row_color_missing);
	if (preview_row_color_missing) {
		preview_row_color = Gtkmm2ext::rgba_to_color (1.0, 0.65, 0.0, 1.0);
	}
	preview_row_color_str = TrackerUtils::color_to_string (preview_row_color);
}

void
Grid::redisplay_global_columns ()
{
	// If no global changes, then skip
	if (!_phenomenal_diff.full) {
		return;
	}

	if (!pattern.earliest_tp) {
		return;
	}

	// Set Time column, row background color, font
	TreeModel::Children::iterator row_it = model->children ().begin ();
	for (int row_idx = 0; row_idx < pattern.global_nrows; row_idx++) {
		// Get existing row, or create one if it does exist
		if (row_it == model->children ().end ()) {
			row_it = model->append ();
		}
		TreeModel::Row row = *row_it++;

		// Time
		Temporal::BBT_Time row_bbt = pattern.earliest_tp->bbt_at_row (row_idx);
		set_cell (row, columns->time, TrackerUtils::bbt_to_string (row_bbt, base ()));

		// If the row is on a bar, beat or otherwise, the color differs
		Temporal::Beats row_beats = pattern.earliest_tp->beats_at_row (row_idx);
		bool is_row_beat = row_beats == row_beats.round_up_to_beat ();
		bool is_row_bar = row_bbt.beats == 1;
		std::string row_background_color = (is_row_beat ? (is_row_bar ?
		                                     bar_background_color_str
		                                     : beat_background_color_str)
		                                    : background_color_str);
		set_cell (row, columns->_background_color, row_background_color);

		set_cell (row, columns->_time_background_color, row_background_color);	}
}

void
Grid::set_rows_per_beat (uint16_t rpb, bool rfs) {
	pattern.update_position_etc (); // Required by set_rows_per_beat
	pattern.set_rows_per_beat (rpb, rfs);
}

void
Grid::redisplay_grid ()
{
	if (editing_editable) {
		return;
	}

	if (!tracker_editor.session) {
		return;
	}

	if (!model) {
		return;
	}

	// Optional timing instrumentation: set ARDOUR_TRACKER_PROFILE=1 in the
	// environment to have the cost of each redisplay stage logged to stderr.
	// Used to track down redisplay regressions without a profiler.
	static const bool profile = getenv ("ARDOUR_TRACKER_PROFILE") != nullptr;
	std::chrono::steady_clock::time_point t_update, t_diff, t_diff2, t_paint, t_end, t_snapshot;
	if (profile) {
		redisplay_profile = RedisplayProfileData ();
		redisplay_profile.active = true;
		redisplay_profile.tracks = pattern.tps.size ();
		for (size_t mti = 0; mti < pattern.tps.size (); ++mti) {
			if (!pattern.tps[mti]->is_midi_track_pattern ()) {
				continue;
			}
			const MidiTrackPattern* mtp = pattern.tps[mti]->midi_track_pattern ();
			redisplay_profile.regions += mtp->mrps.size ();
			redisplay_profile.note_groups = std::max (redisplay_profile.note_groups, (int) mtp->get_ntracks ());
			for (size_t mri = 0; mri < mtp->mrps.size (); ++mri) {
				MidiModelPtr model = pattern.midi_model (mti, mri);
				if (model) {
					redisplay_profile.notes_count += model->notes ().size ();
				}
			}
		}
		redisplay_profile.visible_autos = visible_automation_columns.size ();
		t_update = std::chrono::steady_clock::now ();
	}

	// Batch the redisplay work into a single visual update to avoid
	// flicker when columns are shown/hidden or the schema is rebuilt.
	Glib::RefPtr<Gdk::Window> window = tracker_editor.get_window ();
	if (window) {
		window->freeze_updates ();
	}

	// In case the resolution (lines per beat) has changed
	if (pattern.tps.empty ()) {
		tracker_editor.main_toolbar.delay_spinner.get_adjustment ()->set_lower (0);
		tracker_editor.main_toolbar.delay_spinner.get_adjustment ()->set_upper (0);
	} else {
		tracker_editor.main_toolbar.delay_spinner.get_adjustment ()->set_lower (pattern.tps.front ()->delay_ticks_min ());
		tracker_editor.main_toolbar.delay_spinner.get_adjustment ()->set_upper (pattern.tps.front ()->delay_ticks_max ());
	}

	// Update pattern settings and content
	pattern.update ();

	if (profile) {
		t_diff = std::chrono::steady_clock::now ();
	}

	// After update, compare pattern and prev_pattern to come up with a list of
	// differences to display. For now only worry about redisplaying the
	// changed mti.
	_phenomenal_diff = pattern.phenomenal_diff (prev_pattern);

	if (profile) {
		t_diff2 = std::chrono::steady_clock::now ();
	}

	// Force a full redisplay when the numeric base (hex/dec) changed, since
	// the phenomenal diff does not capture it.
	if (base () != _last_base) {
		_phenomenal_diff.full = true;
		_last_base = base ();
	}

	// Make sure the Gtk::TreeModel schema is large enough for the current
	// pattern.  Rebuilding here creates fresh model columns and TreeView
	// columns when pattern.update() discovers more note or automation
	// tracks than the current schema can hold.
	bool schema_rebuilt = ensure_schema ();
	if (schema_rebuilt || _force_full_redisplay ||
	    (int)model->children ().size () < pattern.global_nrows) {
		// The old model rows and TreeView columns were destroyed (either by
		// ensure_schema() above, by an earlier on-demand growth such as
		// select_available_automation_column(), or by Grid::setup()), or the
		// model does not hold all the rows of the pattern yet.  We must
		// redisplay everything, not just the diff.
		_phenomenal_diff.full = true;
	}
	_force_full_redisplay = false;

	// Redisplay the grid
	paint_full = _phenomenal_diff.full;
	ProfileClock::time_point t_global = profile_start ();
	redisplay_global_columns ();
	profile_add (redisplay_profile.global, t_global);

	ProfileClock::time_point t_pattern = profile_start ();
	redisplay_pattern ();
	profile_add (redisplay_profile.pattern, t_pattern);
	paint_full = false;
	_fresh_rows = false;

	if (profile) {
		t_paint = std::chrono::steady_clock::now ();
	}

	redisplay_current_row ();
	// If the diff is partial, global_nrows is unchanged, so the model cannot
	// contain more rows than needed and the O(nrows) scan is unnecessary.
	if (_phenomenal_diff.full) {
		remove_unused_rows ();
	}

	// remove_unused_rows() may have just erased the row referenced by
	// current_row, leaving it dangling while current_row_idx still looks
	// valid.  Invalidate the index and drop the stale row so the guards in
	// redisplay_row_background(), unset_underline_current_step_edit_cell(),
	// etc. do not dereference it before set_current_row() installs a fresh
	// row.
	if (current_row_idx >= pattern.global_nrows) {
		current_row_idx = BasePattern::INVALID_ROW;
		current_row = Gtk::TreeModel::Row ();
	}

	set_models ();

	// In case tracks have been added or removed
	redisplay_visible_note ();
	redisplay_visible_channel ();
	redisplay_visible_velocity ();
	redisplay_visible_delay ();
	redisplay_visible_note_separator ();
	redisplay_visible_automation ();
	redisplay_visible_automation_separator ();

	tracker_editor.grid_header->align_deferred ();

	// Save pattern to prev_pattern for subsequent phenomenal diff calculation.
	// If the diff is empty the current pattern already matches the
	// previous-state snapshot in everything the diff reads, so skip the deep
	// copy (and the next diff will still be correct).
	if (profile) {
		t_snapshot = std::chrono::steady_clock::now ();
	}

	if (!_phenomenal_diff.empty ()) {
		prev_pattern = pattern;
	}

	if (profile) {
		t_end = std::chrono::steady_clock::now ();
		using std::chrono::duration_cast;
		using std::chrono::microseconds;
		std::cerr << "tracker redisplay: update="
		          << duration_cast<microseconds> (t_diff - t_update).count ()
		          << "us diff="
		          << duration_cast<microseconds> (t_diff2 - t_diff).count ()
		          << "us paint="
		          << duration_cast<microseconds> (t_paint - t_diff2).count ()
		          << "us post="
		          << duration_cast<microseconds> (t_snapshot - t_paint).count ()
		          << "us snapshot="
		          << duration_cast<microseconds> (t_end - t_snapshot).count ()
		          << "us (nrows=" << pattern.global_nrows
		          << ", full=" << (_phenomenal_diff.full ? 1 : 0)
		          << ", ntracks=" << pattern.tps.size () << ")" << std::endl;

		const ProfileDuration categorized =
			redisplay_profile.inter + redisplay_profile.notes +
			redisplay_profile.region_auto + redisplay_profile.track_auto;
		const ProfileDuration other =
			redisplay_profile.pattern > categorized
			? redisplay_profile.pattern - categorized
			: ProfileDuration (0);

		std::cerr << "tracker paint breakdown: global="
		          << duration_cast<microseconds> (redisplay_profile.global).count ()
		          << "us pattern="
		          << duration_cast<microseconds> (redisplay_profile.pattern).count ()
		          << "us inter="
		          << duration_cast<microseconds> (redisplay_profile.inter).count ()
		          << "us notes="
		          << duration_cast<microseconds> (redisplay_profile.notes).count ()
		          << "us region_auto="
		          << duration_cast<microseconds> (redisplay_profile.region_auto).count ()
		          << "us track_auto="
		          << duration_cast<microseconds> (redisplay_profile.track_auto).count ()
		          << "us other="
		          << duration_cast<microseconds> (other).count ()
		          << "us (tracks=" << redisplay_profile.tracks
		          << ", regions=" << redisplay_profile.regions
		          << ", note_groups=" << redisplay_profile.note_groups
		          << ", notes=" << redisplay_profile.notes_count
		          << ", visible_autos=" << redisplay_profile.visible_autos
		          << ")" << std::endl;

		redisplay_profile.active = false;
	}

	// Thaw the window frozen at the top of redisplay_grid().
	if (window) {
		window->thaw_updates ();
	}

	// Keep the audition highlight on top of the rows just repainted.
	if (_preview_row_idx != BasePattern::INVALID_ROW) {
		show_preview_row (_preview_row_idx);
	}

	// Region boundaries may have moved: refresh the overlay.
	queue_draw ();
}

void
Grid::redisplay_grid_direct_call ()
{
	// A synchronous redisplay supersedes any coalesced one still pending.
	_redisplay_idle.disconnect ();
	redisplay_grid ();
}

void
Grid::redisplay_grid_connect_call ()
{
	if (!redisplay_grid_connect_call_enabled) {
		return;
	}

	// Coalesce: a single edit usually emits several signals, and each
	// redisplay runs the whole pattern update.  One redisplay per event loop
	// turn is enough, and keeps typing responsive.
	if (_redisplay_idle.connected ()) {
		return;
	}
	_redisplay_idle = Glib::signal_idle ().connect (sigc::mem_fun (*this, &Grid::on_redisplay_idle));
}

bool
Grid::on_redisplay_idle ()
{
	_redisplay_idle.disconnect ();
	redisplay_grid ();
	return false;
}

void
Grid::flush_pending_redisplay ()
{
	if (_redisplay_idle.connected ()) {
		_redisplay_idle.disconnect ();
		redisplay_grid ();
	}
}

void
Grid::redisplay_undefined_notes (TreeModel::Row& row, int mti)
{
	if (!pattern.tps[mti]->is_midi_track_pattern ()) {
		return;
	}

	// Number of column groups
	size_t ntracks = pattern.tps[mti]->midi_track_pattern ()->get_ntracks ();
	for (size_t cgi = 0; cgi < ntracks; cgi++) {
		redisplay_undefined_note (row, mti, cgi);
	}
}

void
Grid::redisplay_undefined_note (TreeModel::Row& row, int mti, int cgi)
{
	// cgi stands from column group index
	set_cell (row, columns->note_name[mti][cgi], "");
	set_cell (row, columns->channel[mti][cgi], "");
	set_cell (row, columns->velocity[mti][cgi], "");
	set_cell (row, columns->delay[mti][cgi], "");

	// Clear any foreground/cursor/underline state left from a previously
	// visible region, not just its background.
	const std::string& passive_color = passive_foreground_color_str;
	set_cell (row, columns->_note_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_channel_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_velocity_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_delay_foreground_color[mti][cgi], passive_color);
	row[columns->_channel_attributes[mti][cgi]] = Pango::AttrList ();
	row[columns->_velocity_attributes[mti][cgi]] = Pango::AttrList ();
	row[columns->_delay_attributes[mti][cgi]] = Pango::AttrList ();

	// TODO: replace gtk_bases_color by a custom one
	const std::string& bases_color = gtk_bases_color_str;
	set_cell (row, columns->_note_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_channel_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_velocity_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_delay_background_color[mti][cgi], bases_color);
}

void
Grid::redisplay_undefined_automations (TreeModel::Row& row, int mti, const ParameterSet& enabled_params)
{
	for (const Evoral::Parameter& param : enabled_params)
	{
		int cgi = to_cgi (mti, PBD::ID (0), param);
		if (cgi < 0 || (size_t)cgi >= automation_colnums[mti].size ()) {
			continue;
		}
		redisplay_undefined_automation (row, mti, cgi);
	}
}

void
Grid::redisplay_track_separator (int mti)
{
	// The separator follows a track, so the last track does not need one.
	const bool visible = pattern.tps[mti]->enabled &&
		mti + 1 < (int) pattern.tps.size ();
	track_separator_columns[mti]->set_visible (visible);
}

void
Grid::redisplay_track_separator_columns ()
{
	for (size_t mti = 0; mti < pattern.tps.size () && mti < track_separator_columns.size (); mti++) {
		redisplay_track_separator (mti);
	}
}

std::set<int>
Grid::region_boundary_rows (int mti) const
{
	std::set<int> rows;
	if (mti < 0 || mti >= (int)pattern.tps.size ()) {
		return rows;
	}
	if (!pattern.tps[mti]->enabled || !pattern.tps[mti]->is_midi_track_pattern ()) {
		return rows;
	}

	const MidiTrackPattern* mtp = pattern.tps[mti]->midi_track_pattern ();
	const int row_offset = pattern.row_offset[mti];
	for (size_t mri = 0; mri < mtp->mrps.size (); mri++) {
		if (!mtp->mrps[mri]->enabled) {
			continue;
		}
		// First row of the region
		const int start_row = row_offset + mtp->row_offset[mri];
		rows.insert (start_row);
		// First row past the region (its end boundary).  When two regions are
		// adjacent this coincides with the next region's start, so a single
		// line is drawn at the junction.
		rows.insert (start_row + mtp->mrps[mri]->nrows);
	}
	return rows;
}

bool
Grid::on_expose_event (GdkEventExpose* ev)
{
	// Let the TreeView paint its cells and column headers first, then overlay
	// the track boundaries and selected contour on top.  Overriding the class
	// handler (rather than connecting an after-signal handler) also guarantees
	// that the column-header window is painted after its no-window column
	// buttons, even though gtk_tree_view_expose() returns TRUE for that window.
	const bool handled = Gtk::TreeView::on_expose_event (ev);
	on_grid_expose (ev);
	return handled;
}

bool
Grid::on_grid_expose (GdkEventExpose* ev)
{
	if (!model || pattern.global_nrows == 0) {
		return false;
	}

	Glib::RefPtr<Gdk::Window> bin_window = get_bin_window ();
	if (!bin_window) {
		return false;
	}

	const bool is_bin_window = ev->window == bin_window->gobj ();
	bool is_header_window = false;
	if (!is_bin_window) {
		// The TreeView's column-header window is a child of the widget window
		// (the bin window is its sibling).  Its expose reaches this handler,
		// which lets us continue the selected contour through the column labels.
		Glib::RefPtr<Gdk::Window> widget_window = get_window ();
		if (widget_window &&
		    gdk_window_get_parent (ev->window) == widget_window->gobj ()) {
			is_header_window = true;
		}
	}
	if (!is_bin_window && !is_header_window) {
		return false;
	}

	const std::vector<std::pair<int, int> > ranges = track_x_ranges ();
	if (ranges.empty ()) {
		return false;
	}

	// The selected contour is drawn around the current track only while
	// current_tp still matches the pattern at current_mti.  This avoids
	// outlining another track after the current one has been hidden.
	const bool have_contour =
		current_mti >= 0 && current_mti < (int)pattern.tps.size () &&
		current_mti < (int)ranges.size () &&
		pattern.tps[current_mti].get () == current_tp &&
		pattern.tps[current_mti]->enabled &&
		pattern.tps[current_mti]->track;

	std::vector<double> solid_line;

	// Column-header window: draw only the vertical sides of the contour.  The
	// top edge is in TrackHeader and the bottom edge is in the bin window.
	if (is_header_window) {
		if (!have_contour) {
			return false;
		}

		const int left = ranges[current_mti].first;
		const int right = ranges[current_mti].second;
		if (right <= left) {
			return false;
		}

		// take_copy=true: the temporary RefPtr must own a reference.
		// Wrapping a borrowed GdkWindow with take_copy=false would unref it
		// when the RefPtr is destroyed, leaving the TreeView windows stale.
		Cairo::RefPtr<Cairo::Context> cr =
			Glib::wrap (ev->window, true)->create_cairo_context ();
		if (!cr) {
			return false;
		}

		cr->save ();
		cr->rectangle (ev->area.x, ev->area.y, ev->area.width, ev->area.height);
		cr->clip ();

		const Color contour_color =
			UIConfiguration::instance ().color ("gtk_bright_indicator");
		Gtkmm2ext::set_source_rgba (cr, contour_color);
		cr->set_dash (solid_line, 0.0);
		cr->set_line_width (2.0);

		const double height = gdk_window_get_height (ev->window);
		const double x1 = left + 1.0;
		const double x2 = right - 1.0;
		cr->move_to (x1, 0.0);
		cr->line_to (x1, height);
		cr->move_to (x2, 0.0);
		cr->line_to (x2, height);
		cr->stroke ();

		cr->restore ();
		return false;
	}

	// get_background_area () is only non-deprecated in its const version.
	const Gtk::TreeView* tv = this;

	// Do not query rows that the model does not hold (yet).
	const int nrows = std::min (pattern.global_nrows, (int)model->children ().size ());
	if (nrows <= 0) {
		return false;
	}

	// Any visible column can provide the row y coordinates.
	Gtk::TreeViewColumn* y_col = nullptr;
	const std::vector<Gtk::TreeViewColumn*> all_columns = get_columns ();
	for (Gtk::TreeViewColumn* column : all_columns) {
		if (column && column->get_visible ()) {
			y_col = column;
			break;
		}
	}
	if (!y_col) {
		return false;
	}

	// Calibrate the cumulative column x coordinates against the actual bin
	// window position of the first visible column (normally zero).
	int y_col_x = 0;
	for (Gtk::TreeViewColumn* column : all_columns) {
		if (column == y_col) {
			break;
		}
		if (column && column->get_visible ()) {
			y_col_x += column->get_width ();
		}
	}

	Cairo::RefPtr<Cairo::Context> cr = bin_window->create_cairo_context ();
	cr->save ();
	cr->rectangle (ev->area.x, ev->area.y, ev->area.width, ev->area.height);
	cr->clip ();

	const Gtk::TreeModel::Path first_path = to_path (0);
	Gdk::Rectangle first_rect;
	Gdk::Rectangle last_rect;
	tv->get_background_area (first_path, *y_col, first_rect);
	tv->get_background_area (to_path (nrows - 1), *y_col, last_rect);
	const double y_top = first_rect.get_y ();
	const double y_bottom = last_rect.get_y () + last_rect.get_height ();
	const int x_offset = first_rect.get_x () - y_col_x;

	std::vector<double> dashes;
	dashes.push_back (6.0);
	dashes.push_back (6.0);

	// Solid vertical line at each edge of every track band. These replace the
	// old solid colour separator columns. The horizontal region boundaries
	// below stay dashed, but the vertical track boundaries are plain lines.
	cr->set_dash (solid_line, 0.0);
	cr->set_line_width (2.0);
	for (size_t mti = 0; mti < pattern.tps.size () && mti < ranges.size (); mti++) {
		if (!pattern.tps[mti]->enabled || !pattern.tps[mti]->track) {
			continue;
		}

		const int left = ranges[mti].first;
		const int right = ranges[mti].second;
		if (right <= left) {
			continue;
		}

		const Gdk::Color color = gdk_color_from_rgba (pattern.tps[mti]->track->color ());
		cr->set_source_rgba (color.get_red_p (), color.get_green_p (), color.get_blue_p (), 1.0);

		cr->move_to (left + x_offset + 0.5, y_top);
		cr->line_to (left + x_offset + 0.5, y_bottom);
		cr->move_to (right + x_offset - 0.5, y_top);
		cr->line_to (right + x_offset - 0.5, y_bottom);
		cr->stroke ();
	}

	// Horizontal dashed region boundaries, spanning the track band including its
	// neutral padding column.
	for (size_t mti = 0; mti < pattern.tps.size () && mti < ranges.size (); mti++) {
		const std::set<int> rows = region_boundary_rows (mti);
		if (rows.empty ()) {
			continue;
		}

		const int left = ranges[mti].first;
		const int right = ranges[mti].second;
		if (right <= left) {
			continue;
		}

		const Gdk::Color color = gdk_color_from_rgba (pattern.tps[mti]->track->color ());
		cr->set_source_rgba (color.get_red_p (), color.get_green_p (), color.get_blue_p (), 1.0);
		cr->set_dash (dashes, 0.0);
		cr->set_line_width (2.0);

		for (std::set<int>::const_iterator it = rows.begin (); it != rows.end (); ++it) {
			const int row = *it;
			Gdk::Rectangle r;
			double y;
			if (row < nrows) {
				// Boundary between two rows: draw on the top edge of the row.
				tv->get_background_area (to_path (row), *y_col, r);
				y = r.get_y () + 0.5;
			} else if (row == nrows) {
				// A region ending exactly at the bottom of the grid: draw on the
				// bottom edge of the last row.
				tv->get_background_area (to_path (nrows - 1), *y_col, r);
				y = r.get_y () + r.get_height () - 0.5;
			} else {
				continue;
			}
			cr->move_to (left + x_offset, y);
			cr->line_to (right + x_offset, y);
		}
		cr->stroke ();
	}

	// Selected-track contour.  The top edge is drawn by TrackHeader and the
	// vertical sides continue through the column-header window above, so only
	// the vertical sides and the bottom edge are drawn here.
	if (have_contour) {
		const int left = ranges[current_mti].first;
		const int right = ranges[current_mti].second;
		if (right > left) {
			const Color contour_color =
				UIConfiguration::instance ().color ("gtk_bright_indicator");
			Gtkmm2ext::set_source_rgba (cr, contour_color);

			cr->set_dash (solid_line, 0.0);
			cr->set_line_width (2.0);

			const double x1 = left + x_offset + 1.0;
			const double x2 = right + x_offset - 1.0;
			const double bottom = y_bottom - 1.0;
			if (bottom > 0.0 && x2 > x1) {
				cr->move_to (x1, 0.0);
				cr->line_to (x1, bottom);
				cr->move_to (x2, 0.0);
				cr->line_to (x2, bottom);
				cr->move_to (x1, bottom);
				cr->line_to (x2, bottom);
				cr->stroke ();
			}
		}
	}

	cr->restore ();

	return false; // let the event propagate
}

void
Grid::set_right_padding_width (int mti, int width)
{
	right_padding_columns[mti]->set_min_width (width);
	right_padding_columns[mti]->set_max_width (width);
	right_padding_columns[mti]->set_visible (width > 0 && pattern.tps[mti]->enabled);
}

int
Grid::get_track_content_width (int mti) const
{
	return get_track_width (mti) - get_right_padding_width (mti);
}

void
Grid::redisplay_undefined_automation (Gtk::TreeModel::Row& row, int mti, int cgi)
{
	// Set empty foreground
	set_cell (row, columns->automation[mti][cgi], "");
	set_cell (row, columns->automation_delay[mti][cgi], "");

	// Clear any foreground/cursor/underline state left from a previously
	// visible region, not just its background.
	set_cell (row, columns->_automation_foreground_color[mti][cgi], passive_foreground_color_str);
	set_cell (row, columns->_automation_delay_foreground_color[mti][cgi], passive_foreground_color_str);
	row[columns->_automation_attributes[mti][cgi]] = Pango::AttrList ();
	row[columns->_automation_delay_attributes[mti][cgi]] = Pango::AttrList ();

	// Set undefined background color
	const std::string& bases_color = gtk_bases_color_str;
	set_cell (row, columns->_automation_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_automation_delay_background_color[mti][cgi], bases_color);
}

void
Grid::redisplay_note_background (TreeModel::Row& row, int mti, int cgi)
{
	if (!is_valid_note_column (mti, cgi)) {
		return;
	}

	std::string row_background_color = row[columns->_background_color];
	set_cell (row, columns->_note_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_channel_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_velocity_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_delay_background_color[mti][cgi], row_background_color);
}

bool
Grid::is_valid_note_column (int mti, int cgi) const
{
	if (!columns || mti < 0 || (size_t)mti >= columns->note_name.size ()) {
		return false;
	}
	return 0 <= cgi && (size_t)cgi < columns->note_name[mti].size ();
}

bool
Grid::is_valid_automation_column (int mti, int cgi) const
{
	if (!columns || mti < 0 || (size_t)mti >= columns->automation.size ()) {
		return false;
	}
	return 0 <= cgi && (size_t)cgi < columns->automation[mti].size ();
}

void
Grid::redisplay_current_row_background ()
{
	if (current_row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	/* The row being auditioned overrides the current row colour, so the
	 * feedback survives the cursor moving back onto it.
	 */
	const std::string& color = (current_row_idx == _preview_row_idx) ?
		preview_row_color_str :
		(step_edit() ? current_edit_row_color_str : current_row_color_str);

	redisplay_row_background_color (current_row, current_row_idx, color);
}

void
Grid::redisplay_current_note_cursor (TreeModel::Row& row, int mti, int cgi)
{
	if (!is_valid_note_column (mti, cgi)) {
		return;
	}

	const std::string& color = cursor_color_str;

	switch (current_note_type) {
	case TrackerColumn::NoteType::NOTE:
		row[columns->_note_background_color[mti][cgi]] = color;
		break;
	case TrackerColumn::NoteType::CHANNEL:
		row[columns->_channel_background_color[mti][cgi]] = color;
		break;
	case TrackerColumn::NoteType::VELOCITY:
		row[columns->_velocity_background_color[mti][cgi]] = color;
		break;
	case TrackerColumn::NoteType::DELAY:
		row[columns->_delay_background_color[mti][cgi]] = color;
		break;
	default:
		std::cerr << "Grid::redisplay_current_note_cursor: Implementation Error!" << std::endl;
	}
}

void
Grid::redisplay_blank_note_foreground (TreeModel::Row& row, int mti, int cgi)
{
	// Fill with blank
	set_cell (row, columns->note_name[mti][cgi], mk_note_blank ());
	set_cell (row, columns->channel[mti][cgi], mk_ch_blank ());
	set_cell (row, columns->velocity[mti][cgi], mk_vel_blank ());
	set_cell (row, columns->delay[mti][cgi], mk_delay_blank ());

	// Grey out infoless cells
	const std::string& passive_color = passive_foreground_color_str;
	set_cell (row, columns->_note_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_channel_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_velocity_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_delay_foreground_color[mti][cgi], passive_color);
}

void
Grid::redisplay_automation_background (TreeModel::Row& row, int mti, int cgi)
{
	if (!is_valid_automation_column (mti, cgi)) {
		return;
	}

	std::string row_background_color = row[columns->_background_color];
	set_cell (row, columns->_automation_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_automation_delay_background_color[mti][cgi], row_background_color);
}

void
Grid::redisplay_note_foreground (TreeModel::Row& row, int row_idx, int mti, int mri, int cgi)
{
	if (is_note_displayable (row_idx, mti, mri, cgi)) {
		const std::string& active_color = active_foreground_color_str;

		// Notes off
		NotePtr note = pattern.off_note (row_idx, mti, mri, cgi);
		if (note) {
			set_cell (row, columns->note_name[mti][cgi], note_off_str);
			set_cell (row, columns->_note_foreground_color[mti][cgi], active_color);
			int delay = get_off_note_delay (note, row_idx, mti, mri);
			if (delay != 0) {
				set_cell (row, columns->delay[mti][cgi], TrackerUtils::num_to_string (delay, base (), precision ()));
				set_cell (row, columns->_delay_foreground_color[mti][cgi], active_color);
			}
		}

		// Notes on
		note = pattern.on_note (row_idx, mti, mri, cgi);
		if (note) {
			set_cell (row, columns->note_name[mti][cgi], ParameterDescriptor::midi_note_name (note->note ()));
			set_cell (row, columns->_note_foreground_color[mti][cgi], active_color);
			set_cell (row, columns->channel[mti][cgi], TrackerUtils::channel_to_string (note->channel (), base ()));
			set_cell (row, columns->_channel_foreground_color[mti][cgi], active_color);
			set_cell (row, columns->velocity[mti][cgi], TrackerUtils::num_to_string ((int)note->velocity (), base (), precision ()));
			set_cell (row, columns->_velocity_foreground_color[mti][cgi], active_color);
			row[columns->_velocity_alignment[mti][cgi]] = Pango::Alignment::ALIGN_RIGHT;

			int delay = get_on_note_delay (note, row_idx, mti, mri);
			if (delay != 0) {
				set_cell (row, columns->delay[mti][cgi], TrackerUtils::num_to_string (delay, base (), precision ()));
				set_cell (row, columns->_delay_foreground_color[mti][cgi], active_color);
			}
		}
	} else {
		// Too many notes, not displayable
		set_cell (row, columns->note_name[mti][cgi], undisplayable_str);
		set_cell (row, columns->_note_foreground_color[mti][cgi],
		          active_foreground_color_str);
	}
}

void
Grid::redisplay_current_automation_cursor (TreeModel::Row& row, int mti, int cgi)
{
	if (!is_valid_automation_column (mti, cgi)) {
		return;
	}

	const std::string& color = cursor_color_str;

	switch (current_automation_type) {
	case TrackerColumn::AutomationType::AUTOMATION:
		row[columns->_automation_background_color[mti][cgi]] = color;
		break;
	case TrackerColumn::AutomationType::AUTOMATION_DELAY:
		row[columns->_automation_delay_background_color[mti][cgi]] = color;
		break;
	default:
		std::cerr << "Grid::redisplay_current_automation_cursor: Implementation Error!" << std::endl;
	}
}

void
Grid::redisplay_current_cursor ()
{
	if (current_row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	if (current_is_note_type) {
		redisplay_current_note_cursor (current_row, current_mti, current_cgi);
	} else {
		redisplay_current_automation_cursor (current_row, current_mti, current_cgi);
	}
}

void
Grid::redisplay_blank_automation_foreground (TreeModel::Row& row, int mti, int cgi)
{
	// Fill with blank
	set_cell (row, columns->automation[mti][cgi], mk_automation_blank ());
	set_cell (row, columns->automation_delay[mti][cgi], mk_delay_blank ());

	// Fill default foreground color
	set_cell (row, columns->_automation_delay_foreground_color[mti][cgi],
	          passive_foreground_color_str);
}

void
Grid::redisplay_automation (TreeModel::Row& row, int row_idx, int mti, int mri, int cgi, const IDParameter& id_param)
{
	if (is_automation_displayable (row_idx, mti, mri, id_param)) {
		double val = pattern.get_automation_value (row_idx, mti, mri, id_param).first;
		set_cell (row, columns->automation[mti][cgi], TrackerUtils::num_to_string (val, base (), precision ()));
		int delay = pattern.get_automation_delay (row_idx, mti, mri, id_param).first;
		if (delay != 0) {
			set_cell (row, columns->automation_delay[mti][cgi], TrackerUtils::num_to_string (delay, base (), precision ()));
			set_cell (row, columns->_automation_delay_foreground_color[mti][cgi],
			          active_foreground_color_str);
		}
	} else {
		set_cell (row, columns->automation[mti][cgi], undisplayable_str);
	}
	set_cell (row, columns->_automation_foreground_color[mti][cgi],
	          active_foreground_color_str);
}

void
Grid::redisplay_automation_interpolation (TreeModel::Row& row, int row_idx, int mti, int mri, int cgi, const IDParameter& id_param)
{
	double inter_val = get_automation_interpolation_value (row_idx, mti, mri, id_param);
	if (is_int_param (mti, mri, id_param)) {
		set_cell (row, columns->automation[mti][cgi], TrackerUtils::num_to_string ((int)std::round (inter_val), base (), precision ()));
	} else {
		set_cell (row, columns->automation[mti][cgi], TrackerUtils::num_to_string (inter_val, base (), precision ()));
	}
	set_cell (row, columns->_automation_foreground_color[mti][cgi],
	          passive_foreground_color_str);
}

void
Grid::redisplay_cell_background (int row_idx, int col_idx)
{
	Gtk::TreeViewColumn* col = to_col (col_idx);
	if (!col) {
		return;
	}

	int mti = to_mti (col);
	int cgi = to_cgi (col);
	if (mti < 0 || cgi < 0) {
		// Separator / region name / any non-data column.
		return;
	}

	if (row_idx < 0 || pattern.global_nrows <= row_idx) {
		return;
	}

	Gtk::TreeModel::Row row = to_row (row_idx);

	// This path restores cells when a subgrid selection is removed.  Use the
	// same defined/undefined rule as a normal redisplay: on a MIDI track, a
	// row outside every visible region must go back to the undefined colour,
	// not to the row background.  Otherwise removing the selection from a
	// cell whose region was hidden leaves that whole column group painted as
	// if the region were still visible.
	std::string background = row[columns->_background_color];
	if (pattern.tps[mti]->is_midi_track_pattern () &&
	    !is_region_defined (row_idx, mti)) {
		background = gtk_bases_color_str;
	}

	if (is_note_type (col)) {
		set_cell (row, columns->_note_background_color[mti][cgi], background);
		set_cell (row, columns->_channel_background_color[mti][cgi], background);
		set_cell (row, columns->_velocity_background_color[mti][cgi], background);
		set_cell (row, columns->_delay_background_color[mti][cgi], background);
	} else if (is_automation_type (col)) {
		set_cell (row, columns->_automation_background_color[mti][cgi], background);
		set_cell (row, columns->_automation_delay_background_color[mti][cgi], background);
	}
}

void
Grid::redisplay_row_background (Gtk::TreeModel::Row& row, int row_idx)
{
	if (row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	/* The row being auditioned keeps its preview colour until the audition is
	 * over, even when it is repainted in the meantime (moving the cursor,
	 * following the playhead, ...).
	 */
	if (row_idx == _preview_row_idx) {
		redisplay_row_background_color (row, row_idx, preview_row_color_str);
	} else {
		redisplay_row_background_color (row, row_idx, row[columns->_background_color]);
	}
}

void
Grid::redisplay_row_background_color (Gtk::TreeModel::Row& row, int row_idx, const std::string& color)
{
	set_cell (row, columns->_time_background_color, color);
	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		redisplay_row_mti_background_color (row, row_idx, mti, color);
	}
}

void
Grid::redisplay_row_mti_background_color (Gtk::TreeModel::Row& row, int row_idx, int mti, const std::string& color)
{
	const bool region_defined = is_region_defined (row_idx, mti);

	if (pattern.tps[mti]->is_midi_track_pattern ()) {
		// If this row is outside the region (including a region that has just
		// been hidden), keep the note cells at the undefined/base colour rather
		// than leaving a stale current-row highlight on them.
		const std::string& note_background =
			region_defined ? color : gtk_bases_color_str;
		redisplay_row_mti_notes_background_color (row, row_idx, mti, note_background);

		if (!region_defined) {
			// Region-automation cells are not covered by the track automation
			// parameter set below. Clear them explicitly when the region is not
			// present on this row, otherwise an old current-row highlight can
			// remain painted there.
			const MidiTrackPattern* mtp = pattern.tps[mti]->midi_track_pattern ();
			for (const Evoral::Parameter& param : mtp->enabled_region_params) {
				const int cgi = to_cgi (mti, PBD::ID (0), param);
				if (cgi < 0 || (size_t) cgi >= automation_colnums[mti].size ()) {
					continue;
				}
				set_cell (row, columns->_automation_background_color[mti][cgi], gtk_bases_color_str);
				set_cell (row, columns->_automation_delay_background_color[mti][cgi], gtk_bases_color_str);
			}
		}
	}

	// Set current row background colors for MIDI and track automations
	int mri = pattern.to_mri (row_idx, mti);
	IDParameterSet id_params = pattern.get_enabled_parameters (mti, mri);
	redisplay_row_mti_automations_background_color (row, row_idx, mti, id_params, color);
}

void
Grid::redisplay_row_mti_notes_background_color (Gtk::TreeModel::Row& row, int row_idx, int mti, const std::string& color)
{
	size_t available = note_colnums[mti].size ();
	for (size_t cgi = 0; cgi < pattern.tps[mti]->midi_track_pattern ()->get_ntracks () && cgi < available; cgi++) {
		set_cell (row, columns->_note_background_color[mti][cgi], color);
		set_cell (row, columns->_channel_background_color[mti][cgi], color);
		set_cell (row, columns->_velocity_background_color[mti][cgi], color);
		set_cell (row, columns->_delay_background_color[mti][cgi], color);
	}
}

void
Grid::redisplay_row_mti_automations_background_color (Gtk::TreeModel::Row& row, int row_idx, int mti, const IDParameterSet& id_params, const std::string& color)
{
	for (const IDParameter& id_param : id_params) {
		int cgi = to_cgi (mti, id_param);
		if (cgi < 0 || (size_t)cgi >= automation_colnums[mti].size ()) {
			continue;
		}
		row[columns->_automation_background_color[mti][cgi]] = color;
		row[columns->_automation_delay_background_color[mti][cgi]] = color;
	}
}

void
Grid::redisplay_current_row ()
{
	// Clear the old current-row highlight before doing anything else.  If the
	// row is no longer valid, set_current_row() will not run and the previous
	// row segment would otherwise keep its highlight.
	if (current_row_idx != BasePattern::INVALID_ROW && current_row) {
		redisplay_row_background (current_row, current_row_idx);
	}

	int current_row_idx_from_beats = pattern.row_at_beats (current_beats);

	// A schema rebuild can change the global pattern range. If the old cursor
	// beats are now outside that range, keep the same row index (clamped to the
	// new row count) rather than dropping the cursor to row 0.
	if (current_row_idx_from_beats == BasePattern::INVALID_ROW &&
	    _restore_row_idx != BasePattern::INVALID_ROW &&
	    pattern.global_nrows > 0) {
		current_row_idx_from_beats = std::min (_restore_row_idx, pattern.global_nrows - 1);
	}
	_restore_row_idx = BasePattern::INVALID_ROW;

	if (current_row_idx_from_beats == BasePattern::INVALID_ROW) {
		return;
	}

	if (is_current_col_defined () &&
	    is_cell_defined (to_path (current_row_idx_from_beats), current_col)) {
		set_current_cursor (current_row_idx_from_beats, current_col, false, false);
	} else {
		// The row may still exist even when the saved cursor cell belongs to a
		// region that is no longer visible. Keep the row in that case.
		set_current_row (current_row_idx_from_beats);
	}
}

void
Grid::redisplay_pattern ()
{
	if (_phenomenal_diff.full)
	{
		for (size_t mti = 0; mti < pattern.tps.size (); mti++)
		{
			redisplay_track (mti);
		}
	} else {
		for (const PatternPhenomenalDiff::Mti2TrackPatternDiff::value_type& mti_tpd : _phenomenal_diff.mti2tp_diff)
		{
			redisplay_track (mti_tpd.first, mti_tpd.second.get ());
		}
	}
}

void
Grid::redisplay_track (int mti, const TrackPatternPhenomenalDiff* tp_diff)
{
	if (!pattern.tps[mti]->enabled)
		return;

	if (pattern.tps[mti]->is_midi_track_pattern ()) {
		redisplay_midi_track (mti,
		                      *pattern.tps[mti]->midi_track_pattern (),
		                      tp_diff ? tp_diff->midi_track_pattern_phenomenal_diff () : 0);
	} else if (pattern.tps[mti]->is_audio_track_pattern ()) {
		redisplay_audio_track (mti,
		                       *pattern.tps[mti]->audio_track_pattern (),
		                       tp_diff ? tp_diff->audio_track_pattern_phenomenal_diff () : 0);
	} else {
		std::cout << "Not implemented" << std::endl;
	}
}

void
Grid::redisplay_midi_track (int mti, const MidiTrackPattern& mtp, const MidiTrackPatternPhenomenalDiff* mtp_diff)
{
	if (mtp_diff == 0 || mtp_diff->full) {
		ProfileClock::time_point t_inter = profile_start ();
		redisplay_inter_midi_regions (mti);
		profile_add (redisplay_profile.inter, t_inter);
		for (size_t mri = 0; mri < mtp.mrps.size (); mri++) {
			redisplay_midi_region (mti, mri, *mtp.mrps[mri]);
		}
		ProfileClock::time_point t_track_auto = profile_start ();
		redisplay_track_all_automations (mti, mtp.track_all_automations_pattern);
		profile_add (redisplay_profile.track_auto, t_track_auto);
	} else {
		// TODO: optimize redisplay_inter_midi_regions so that it only redisplay new inter midi regions
		ProfileClock::time_point t_inter = profile_start ();
		redisplay_inter_midi_regions (mti);
		profile_add (redisplay_profile.inter, t_inter);
		for (const MidiTrackPatternPhenomenalDiff::Mri2MidiRegionPatternDiff::value_type& mri_rpd : mtp_diff->mri2mrp_diff) {
			size_t mri = mri_rpd.first;
			redisplay_midi_region (mti, mri, *mtp.mrps[mri], &mri_rpd.second);
		}
		ProfileClock::time_point t_track_auto = profile_start ();
		redisplay_track_all_automations (mti, mtp.track_all_automations_pattern, &mtp_diff->taap_diff);
		profile_add (redisplay_profile.track_auto, t_track_auto);
	}
}

void
Grid::redisplay_track_all_automations (int mti, const TrackAllAutomationsPattern& taap, const TrackAllAutomationsPatternPhenomenalDiff* taap_diff)
{
	if (taap_diff == 0 || taap_diff->full) {
		redisplay_main_automations (mti, taap.main_automation_pattern);
		for (const auto& id_pap : taap.id_to_processor_automation_pattern) {
			redisplay_processor_automations (mti, *id_pap.second);
		}
	} else {
		redisplay_main_automations (mti, taap.main_automation_pattern, &taap_diff->main_automation_pattern_phenomenal_diff);
		for (const auto& id_pappd : taap_diff->id_to_processor_automation_pattern_phenomenal_diff) {
			const PBD::ID& id = id_pappd.first;
			auto it = taap.id_to_processor_automation_pattern.find (id);
			if (it != taap.id_to_processor_automation_pattern.end ()) {
				redisplay_processor_automations (mti, *it->second, &id_pappd.second);
			}
		}
	}
}

void
Grid::redisplay_main_automations (int mti, const MainAutomationPattern& map, const AutomationPatternPhenomenalDiff* map_diff)
{
	redisplay_track_automations (mti, PBD::ID (0), map, map_diff);
}

void
Grid::redisplay_processor_automations (int mti, const ProcessorAutomationPattern& pap, const AutomationPatternPhenomenalDiff* pap_diff)
{
	redisplay_track_automations (mti, pap.id (), pap, pap_diff);
}

void
Grid::redisplay_track_automations (int mti, const PBD::ID& id, const TrackAutomationPattern& tap, const AutomationPatternPhenomenalDiff* tap_diff)
{
	if (tap_diff == 0 || tap_diff->full) {
		for (const Evoral::Parameter& param : tap.get_enabled_parameters ()) {
			redisplay_track_automation_param (mti, tap, IDParameter (id, param));
		}
	} else {
		for (AutomationPatternPhenomenalDiff::Param2RowsPhenomenalDiff::const_iterator it = tap_diff->param2rows_diff.begin (); it != tap_diff->param2rows_diff.end (); ++it) {
			redisplay_track_automation_param (mti, tap, IDParameter (id, it->first), &it->second);
		}
	}
}

void
Grid::redisplay_track_automation_param (int mti, const TrackAutomationPattern& tap, const IDParameter& id_param, const RowsPhenomenalDiff* rows_diff)
{
	int cgi = to_cgi (mti, id_param);
	if (cgi < 0 || (size_t)cgi >= automation_colnums[mti].size ()) {
		return;
	}

	if (rows_diff == 0 || rows_diff->full) {
		for (int row_idx = 0; row_idx < tap.nrows; row_idx++) {
			redisplay_track_automation_param_row (mti, cgi, row_idx, tap, id_param);
		}
	} else {
		for (std::set<int>::const_iterator it = rows_diff->rows.begin (); it != rows_diff->rows.end (); ++it) {
			redisplay_track_automation_param_row (mti, cgi, *it, tap, id_param);
		}
	}
}

void
Grid::redisplay_track_automation_param_row (int mti, int cgi, int row_idx, const TrackAutomationPattern& tap, const IDParameter& id_param)
{
	// A stale diff or nested pattern range must never turn a failed row lookup
	// into a dereference of a default-constructed Gtk::TreeModel::Row.
	if (!model || row_idx < 0 || row_idx >= (int)model->children ().size ()) {
		return;
	}

	// TODO: optimize!
	Gtk::TreeModel::Row row = to_row (row_idx);
	if (!row) {
		return;
	}

	int mri = -1;
	int automation_count = pattern.control_events_count (row_idx, mti, mri, id_param);

	// Fill background colors
	redisplay_automation_background (row, mti, cgi);

	// Fill default blank foreground text and color
	redisplay_blank_automation_foreground (row, mti, cgi);

	if (automation_count > 0) {
		redisplay_automation (row, row_idx, mti, mri, cgi, id_param);
	} else {
		redisplay_automation_interpolation (row, row_idx, mti, mri, cgi, id_param);
	}
}

void
Grid::redisplay_inter_midi_regions (int mti)
{
	// The set of region automation parameters is the same for every undefined
	// row, so compute it once per track.  Use the track-wide enabled set rather
	// than the first region's parameters: a region that is hidden can be the
	// only one with a particular automation column visible, and its cells must
	// still be cleared.
	ParameterSet enabled_params;
	if (const MidiTrackPattern* mtp = pattern.tps[mti]->midi_track_pattern ()) {
		enabled_params = mtp->enabled_region_params;
	}

	TreeModel::Children::iterator row_it = model->children ().begin ();
	const int nrows = std::min (pattern.global_nrows, (int)model->children ().size ());
	for (int row_idx = 0; row_idx < nrows; row_idx++, ++row_it) {
		// Get row
		TreeModel::Row row = *row_it;
		if (pattern.to_mri (row_idx, mti) < 0) {
			redisplay_undefined_notes (row, mti);
			redisplay_undefined_automations (row, mti, enabled_params);
		}
	}
}

void
Grid::redisplay_midi_region (int mti, int mri, const MidiRegionPattern& mrp, const MidiRegionPatternPhenomenalDiff* mrp_diff)
{
	if (!pattern.midi_region_pattern (mti, mri).enabled)
		return;

	ProfileClock::time_point t_notes = profile_start ();
	redisplay_region_notes (mti, mri, mrp.mnp, mrp_diff ? &mrp_diff->mnp_diff : 0);
	profile_add (redisplay_profile.notes, t_notes);

	ProfileClock::time_point t_region_auto = profile_start ();
	redisplay_region_automations (mti, mri, mrp.mrap, mrp_diff ? &mrp_diff->mrap_diff : 0);
	profile_add (redisplay_profile.region_auto, t_region_auto);
}

void
Grid::redisplay_region_notes (int mti, int mri, const MidiNotesPattern& mnp, const MidiNotesPatternPhenomenalDiff* mnp_diff)
{
	size_t available = note_colnums[mti].size ();
	if (mnp_diff == 0 || mnp_diff->full) {
		for (size_t cgi = 0; cgi < mnp.ntracks && cgi < available; cgi++) {
			redisplay_note_column (mti, mri, cgi, mnp);
		}
	} else {
		const MidiNotesPatternPhenomenalDiff::Cgi2RowsPhenomenalDiff& cgi2rows_diff = mnp_diff->cgi2rows_diff;
		for (MidiNotesPatternPhenomenalDiff::Cgi2RowsPhenomenalDiff::const_iterator it = cgi2rows_diff.begin (); it != cgi2rows_diff.end (); ++it) {
			if ((size_t)it->first < available) {
				redisplay_note_column (mti, mri, it->first, mnp, &it->second);
			}
		}
	}
}

void
Grid::redisplay_region_automations (int mti, int mri, const MidiRegionAutomationPattern& mrap, const MidiRegionAutomationPatternPhenomenalDiff* mrap_diff)
{
	if (mrap_diff == 0 || mrap_diff->full || mrap_diff->ap_diff.full) {
		const MidiTrackPattern* mtp = pattern.tps[mti]->midi_track_pattern ();
		for (ParameterSetConstIt it = mtp->enabled_region_params.begin (); it != mtp->enabled_region_params.end (); ++it)
		{
			const Evoral::Parameter& param = *it;
			// Make sure the param of that region, this may not be the case if
			// it was just added to the tracker interface and another region
			// was already displaying that parameter.
			//
			// TODO: An alternate way to deal with that would be to enable such
			// region during TrackerEditor::setup, Grid::setup or
			// Pattern::setup.
			pattern.midi_region_pattern (mti, mri).mrap.set_param_enabled (param, true);
			redisplay_region_automation_param (mti, mri, mrap, param);
		}
	} else {
		const AutomationPatternPhenomenalDiff& ap_diff = mrap_diff->ap_diff;
		for (AutomationPatternPhenomenalDiff::Param2RowsPhenomenalDiff::const_iterator it = ap_diff.param2rows_diff.begin (); it != ap_diff.param2rows_diff.end (); ++it)
		{
			redisplay_region_automation_param (mti, mri, mrap, it->first, &it->second);
		}
	}
}

void
Grid::redisplay_region_automation_param (int mti, int mri, const MidiRegionAutomationPattern& mrap, const Evoral::Parameter& param, const RowsPhenomenalDiff* rows_diff)
{
	int cgi = to_cgi (mti, PBD::ID (0), param);
	if (cgi < 0 || (size_t)cgi >= automation_colnums[mti].size ()) {
		return;
	}

	int row_offset = get_row_offset (mti, mri);
	if (rows_diff == 0 || rows_diff->full) {
		for (int row_idx = 0; row_idx < mrap.nrows; row_idx++) {
			redisplay_region_automation_param_row (mti, mri, cgi, row_idx + row_offset, mrap, param);
		}
	} else {
		for (std::set<int>::const_iterator it = rows_diff->rows.begin (); it != rows_diff->rows.end (); ++it) {
			redisplay_region_automation_param_row (mti, mri, cgi, *it + row_offset, mrap, param);
		}
	}
}

void
Grid::redisplay_region_automation_param_row (int mti, int mri, int cgi, int row_idx, const MidiRegionAutomationPattern& mrap, const Evoral::Parameter& param)
{
	IDParameter id_param (PBD::ID (0), param);
	// TODO: optimize!
	Gtk::TreeModel::Row row = to_row (row_idx);
	int automation_count = pattern.control_events_count (row_idx, mti, mri, id_param);

	// Fill background colors
	redisplay_automation_background (row, mti, cgi);

	// Fill default blank foreground text and color
	redisplay_blank_automation_foreground (row, mti, cgi);

	if (automation_count > 0) {
		redisplay_automation (row, row_idx, mti, mri, cgi, id_param);
	} else {
		redisplay_automation_interpolation (row, row_idx, mti, mri, cgi, id_param);
	}
}

void
Grid::redisplay_note_column (int mti, int mri, int cgi, const MidiNotesPattern& mnp, const RowsPhenomenalDiff* rows_diff)
{
	int row_offset = get_row_offset (mti, mri);
	if (rows_diff == 0 || rows_diff->full) {
		const int row_size = get_row_size (mti, mri);

		// Fetch the first row once, then walk the model sequentially.  The
		// previous code called to_row() for every row of every note column
		// group, which was needlessly expensive even with the get_iter()
		// optimization.
		Gtk::TreeModel::iterator row_it = model->get_iter (to_path (row_offset));
		if (!row_it) {
			error << string_compose (
				_("programming error: tracker row %1 does not exist in the grid model"),
				row_offset) << endmsg;
			assert (row_it);
			return;
		}

		for (int rrrow_idx = 0; rrrow_idx < row_size; rrrow_idx++) {
			Gtk::TreeModel::Row row = *row_it;
			redisplay_note_row (row, mti, mri, cgi, row_offset + rrrow_idx, mnp);
			++row_it;
		}
	} else {
		for (std::set<int>::const_iterator row_it = rows_diff->rows.begin (); row_it != rows_diff->rows.end (); ++row_it) {
			redisplay_note (mti, mri, cgi, row_offset + *row_it, mnp);
		}
	}
}

void
Grid::redisplay_note (int mti, int mri, int cgi, int row_idx, const MidiNotesPattern& mnp)
{
	Gtk::TreeModel::Row row = to_row (row_idx);
	redisplay_note_row (row, mti, mri, cgi, row_idx, mnp);
}

void
Grid::redisplay_note_row (Gtk::TreeModel::Row& row, int mti, int mri, int cgi, int row_idx, const MidiNotesPattern& mnp)
{
	// On a freshly built model, leave empty note cells empty.  The note
	// column cell-data function renders the blank placeholder, passive
	// foreground and row background on demand, for visible rows only.  This
	// avoids writing ~12 TreeModel cells for every row and column group.
	if (!_fresh_rows) {
		// Fill background colors
		// TODO: optimize, should only need to redisplay note bg once
		redisplay_note_background (row, mti, cgi);

		// Fill with blank foreground text and colors
		redisplay_blank_note_foreground (row, mti, cgi);
	}

	// Display note
	size_t off_notes_count = pattern.off_notes_count (row_idx, mti, mri, cgi);
	size_t on_notes_count = pattern.on_notes_count (row_idx, mti, mri, cgi);
	if (0 < on_notes_count || 0 < off_notes_count) {
		redisplay_note_foreground (row, row_idx, mti, mri, cgi);
	}
}

void
Grid::note_cell_data (Gtk::CellRenderer* renderer, const Gtk::TreeModel::iterator& iter, int mti, int cgi, TrackerColumn::NoteType type)
{
	CellRendererText* text_renderer = dynamic_cast<CellRendererText*> (renderer);
	if (!text_renderer) {
		return;
	}

	const Gtk::TreeModelColumn<std::string>* text_col = 0;
	const Gtk::TreeModelColumn<std::string>* foreground_col = 0;
	const Gtk::TreeModelColumn<std::string>* background_col = 0;
	const std::string* blank = 0;

	switch (type) {
	case TrackerColumn::NoteType::NOTE:
		text_col = &columns->note_name[mti][cgi];
		foreground_col = &columns->_note_foreground_color[mti][cgi];
		background_col = &columns->_note_background_color[mti][cgi];
		blank = &mk_note_blank ();
		break;
	case TrackerColumn::NoteType::CHANNEL:
		text_col = &columns->channel[mti][cgi];
		foreground_col = &columns->_channel_foreground_color[mti][cgi];
		background_col = &columns->_channel_background_color[mti][cgi];
		blank = &mk_ch_blank ();
		break;
	case TrackerColumn::NoteType::VELOCITY:
		text_col = &columns->velocity[mti][cgi];
		foreground_col = &columns->_velocity_foreground_color[mti][cgi];
		background_col = &columns->_velocity_background_color[mti][cgi];
		blank = &mk_vel_blank ();
		break;
	case TrackerColumn::NoteType::DELAY:
		text_col = &columns->delay[mti][cgi];
		foreground_col = &columns->_delay_foreground_color[mti][cgi];
		background_col = &columns->_delay_background_color[mti][cgi];
		blank = &mk_delay_blank ();
		break;
	default:
		return;
	}

	Gtk::TreeModel::Row row = *iter;
	std::string text = row[*text_col];
	std::string background = row[*background_col];

	// Undefined cells (outside any region) intentionally have no content.  They
	// are marked with the gtk_bases background colour by
	// redisplay_undefined_note().  Do not turn them into blank placeholders.
	if (text.empty () && !background.empty () &&
	    background == gtk_bases_color_str) {
		return;
	}

	if (text.empty ()) {
		text_renderer->property_text () = *blank;
	}

	if (std::string (row[*foreground_col]).empty ()) {
		text_renderer->property_foreground () =
			passive_foreground_color_str;
	}

	if (background.empty ()) {
		std::string row_background = row[columns->_background_color];
		text_renderer->property_cell_background () = row_background;
	}
}

void
Grid::automation_cell_data (Gtk::CellRenderer* renderer, const Gtk::TreeModel::iterator& iter, int mti, int cgi)
{
	CellRendererText* text_renderer = dynamic_cast<CellRendererText*> (renderer);
	if (!text_renderer) {
		return;
	}

	Gtk::TreeModel::Row row = *iter;
	text_renderer->property_text () =
		align_number_for_decimals (row[columns->automation[mti][cgi]]);
}

std::string
Grid::align_number_for_decimals (const std::string& text) const
{
	if (text.empty () || !TrackerUtils::is_number<double> (text, base ())) {
		return text;
	}

	// Right-align with a fixed-width suffix so that the unit digit stays in the
	// same place for both integers and values with a fractional part.  The
	// suffix is the decimal point plus the maximum number of fractional digits;
	// integers get the whole suffix as trailing spaces.
	const size_t point = TrackerUtils::point_position (text);
	const int suffix = point < text.size () ? (int) (text.size () - point) : 0;
	const int target = precision () + 1;

	if (suffix >= target) {
		return text;
	}

	std::string padded = text;
	padded.append (target - suffix, ' ');
	return padded;
}

void
Grid::redisplay_selection ()
{
	if (!model) {
		return;
	}

	// The model may temporarily hold more rows than the pattern (old rows are
	// removed after the redisplay), but it must never hold fewer.  Clamp to
	// both so that to_row() cannot run past the end of the model.
	const int model_nrows = (int)model->children ().size ();
	const int max_row_idx = std::min (pattern.global_nrows, model_nrows) - 1;
	if (max_row_idx < 0) {
		return;
	}

	const int max_col_idx = (int)get_columns ().size () - 1;

	if (_subgrid_selector.has_prev_selection ()) {
		int top_row_idx = std::max (_subgrid_selector.prev_top_row_idx, 0);
		int bottom_row_idx = std::min (_subgrid_selector.prev_bottom_row_idx, max_row_idx);
		int left_col_idx = std::max (_subgrid_selector.prev_left_col_idx, 0);
		int right_col_idx = std::min (_subgrid_selector.prev_right_col_idx, max_col_idx);
		// Undisplay selection
		for (int row_idx = top_row_idx; row_idx <= bottom_row_idx; row_idx++) {
			for (int col_idx = left_col_idx; col_idx <= right_col_idx; col_idx++) {
				Gtk::TreeViewColumn* col = to_col (col_idx);
				if (!is_note_type (col) && !is_automation_type (col)) {
					// The selection rectangle may span separators, the
					// region name column, etc.  They hold no cell data.
					continue;
				}
				redisplay_cell_background (row_idx, col_idx);
			}
		}
		// Redisplay current row background and cursor possibly deleted
		// by previous selection (TODO: redundant most of the time)
		redisplay_current_row_background ();
		redisplay_current_cursor ();
	}
	if (_subgrid_selector.has_selection ()) {
		if (_subgrid_selector.has_destination ()) {
			int top_row_idx = std::max (_subgrid_selector.top_row_idx, 0);
			int bottom_row_idx = std::min (_subgrid_selector.bottom_row_idx, max_row_idx);
			int left_col_idx = std::max (_subgrid_selector.left_col_idx, 0);
			int right_col_idx = std::min (_subgrid_selector.right_col_idx, max_col_idx);
			// Display selection
			for (int row_idx = top_row_idx; row_idx <= bottom_row_idx; row_idx++) {
				for (int col_idx = left_col_idx; col_idx <= right_col_idx; col_idx++) {
					redisplay_cell_selection (row_idx, col_idx);
				}
			}
		}
	}
}

void
Grid::redisplay_cell_selection (int row_idx, int col_idx)
{
	Gtk::TreeViewColumn* col = to_col (col_idx);
	if (!is_note_type (col) && !is_automation_type (col)) {
		return;
	}
	if (is_cell_defined (row_idx, col)) {
		if (is_note_type (col)) {
			redisplay_note_cell_selection (row_idx, col);
		} else {
			redisplay_automation_cell_selection (row_idx, col);
		}
	}
}

void
Grid::redisplay_note_cell_selection (int row_idx, const Gtk::TreeViewColumn* col)
{
	// TODO: can be refactored with Grid::redisplay_current_note_cursor
	int mti = to_mti (col);
	int cgi = to_cgi (col);
	Gtk::TreeModel::Row row = to_row (row_idx);
	const std::string& sel_color = selection_color_str;
	switch (get_note_type (col)) {
	case TrackerColumn::NoteType::NOTE:
		set_cell (row, columns->_note_background_color[mti][cgi], sel_color);
		break;
	case TrackerColumn::NoteType::CHANNEL:
		set_cell (row, columns->_channel_background_color[mti][cgi], sel_color);
		break;
	case TrackerColumn::NoteType::VELOCITY:
		set_cell (row, columns->_velocity_background_color[mti][cgi], sel_color);
		break;
	case TrackerColumn::NoteType::DELAY:
		set_cell (row, columns->_delay_background_color[mti][cgi], sel_color);
		break;
	default:
		std::cerr << "Grid::redisplay_note_cell_selection: Implementation Error!" << std::endl;
	}
}

void
Grid::redisplay_automation_cell_selection (int row_idx, const Gtk::TreeViewColumn* col)
{
	// TODO: can be refactored with Grid::redisplay_current_automation_cursor
	int mti = to_mti (col);
	int cgi = to_cgi (col);
	Gtk::TreeModel::Row row = to_row (row_idx);
	const std::string& sel_color = selection_color_str;
	switch (get_automation_type (col)) {
	case TrackerColumn::AutomationType::AUTOMATION:
		set_cell (row, columns->_automation_background_color[mti][cgi], sel_color);
		break;
	case TrackerColumn::AutomationType::AUTOMATION_DELAY:
		set_cell (row, columns->_automation_delay_background_color[mti][cgi], sel_color);
		break;
	default:
		std::cerr << "Grid::redisplay_automation_cell_selection: Implementation Error!" << std::endl;
	}
}

void
Grid::remove_unused_rows ()
{
	if (!model || pattern.global_nrows >= (int)model->children ().size ()) {
		return;
	}
	TreeModel::Children::const_iterator row_it = model->children ().begin ();
	std::advance (row_it, pattern.global_nrows);
	for (; row_it != model->children ().end ();) {
		row_it = model->erase (row_it);
	}
}

void
Grid::unset_underline_current_step_edit_cell ()
{
	// remove_unused_rows() invalidates current_row_idx when it erases the
	// cached row.  Bail out rather than dereferencing the stale current_row.
	if (current_row_idx == BasePattern::INVALID_ROW) {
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

	if (current_is_note_type) {
		unset_underline_current_step_edit_note_cell ();
	} else {
		unset_underline_current_step_edit_automation_cell ();
	}
}

void
Grid::unset_underline_current_step_edit_note_cell ()
{
	Gtk::TreeModel::Row& row = current_row;
	int mti = current_mti;
	int cgi = current_cgi;
	switch (current_note_type) {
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
	Gtk::TreeModel::Row& row = current_row;
	int mti = current_mti;
	int cgi = current_cgi;
	switch (current_automation_type) {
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
	// current_row/current_col can point to an undefined cell after
	// follow_playhead() has moved the cursor over an inter-region gap.
	if (!is_current_cursor_defined ()) {
		return;
	}

	if (step_edit()) {
		if (current_is_note_type) {
			set_underline_current_step_edit_note_cell ();
		} else {
			set_underline_current_step_edit_automation_cell ();
		}
	}
}

void
Grid::set_underline_current_step_edit_note_cell ()
{
	Gtk::TreeModel::Row& row = current_row;
	int row_idx = current_row_idx;
	int mti = current_mti;
	int cgi = current_cgi;
	switch (current_note_type) {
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
	Gtk::TreeModel::Row& row = current_row;
	int row_idx = current_row_idx;
	int mti = current_mti;
	int mri = current_mri;
	int cgi = current_cgi;
	switch (current_automation_type) {
	case TrackerColumn::AutomationType::AUTOMATION: {
		std::string val_str = row[columns->automation[mti][cgi]];
		if (is_blank (val_str)) {
			break;
		}
		IDParameter id_param = get_id_param (mti, cgi);
		double l = lower (current_row, mti, id_param);
		double u = upper (current_row, mti, id_param);
		double mlu = std::max (std::abs (l), std::abs (u));
		int min_pos = is_int_param (current_mti, current_mri, id_param) ? 0 : MainToolbar::min_position;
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
Grid::redisplay_audio_track (int mti, const AudioTrackPattern& atp, const AudioTrackPatternPhenomenalDiff* atp_diff)
{
	// Audio tracks only expose automation (main and processor), the audio
	// content itself is not represented.  The automation pass below repaints
	// every row of the track pattern (or only the rows that changed), so
	// there is no need for an inter-region blanking pass as with MIDI.
	if (atp_diff == 0 || atp_diff->full) {
		ProfileClock::time_point t_track_auto = profile_start ();
		redisplay_track_all_automations (mti, atp.track_all_automations_pattern);
		profile_add (redisplay_profile.track_auto, t_track_auto);
	} else {
		ProfileClock::time_point t_track_auto = profile_start ();
		redisplay_track_all_automations (mti, atp.track_all_automations_pattern, &atp_diff->taap_diff);
		profile_add (redisplay_profile.track_auto, t_track_auto);
	}
}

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
Grid::column_content_type (int col_idx) const
{
	return column_content_type (to_col (col_idx));
}

bool
Grid::is_cell_content_compatible (const Gtk::TreeViewColumn* col, ColumnContentType type) const
{
	return column_content_type_compatible (type, column_content_type (col));
}

bool
Grid::set_cell_content (int row_idx, int col_idx, const std::string& text, ColumnContentType type)
{
	if (!is_cell_defined (row_idx, col_idx)) {
		return false;
	}

	Gtk::TreeViewColumn* col = to_col (col_idx);
	if (!is_cell_content_compatible (col, type)) {
		return false;
	}

	Gtk::TreeModel::Path path = to_path (row_idx);
	int mti = to_mti (col);
	int cgi = to_cgi (col);
	int mri = to_mri (path, col);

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
Grid::get_cell_content (int row_idx, int col_idx) const
{
	const TreeViewColumn* col = to_col (col_idx);
	Gtk::TreeModel::Path path = to_path (row_idx);
	int mti = to_mti (col);
	int cgi = to_cgi (col);
	int mri = to_mri (path, col);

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
	const int top_row_idx = selector.top_row_idx;
	const int bottom_row_idx = selector.bottom_row_idx;
	const int ncols = (int)get_columns ().size ();

	// Interpolation needs two rows: the top and bottom rows define the
	// endpoints, and their selected columns must contain existing values.
	if (top_row_idx < 0 || bottom_row_idx < 0 ||
	    top_row_idx >= bottom_row_idx || bottom_row_idx >= nrows) {
		return;
	}

	const int left_col_idx = std::max (0, selector.left_col_idx);
	const int right_col_idx = std::min (ncols - 1, selector.right_col_idx);
	if (right_col_idx < left_col_idx) {
		return;
	}

	{
		BulkEdit bulk (tracker_editor, _("interpolate"));

		for (int col_idx = left_col_idx; col_idx <= right_col_idx; ++col_idx) {
			if (!is_editable (col_idx) || !is_visible (col_idx)) {
				continue;
			}

			Gtk::TreeViewColumn* col = to_col (col_idx);
			if (!col || column_content_type (col_idx) == ColumnContentType::EMPTY) {
				continue;
			}

			const int mti = to_mti (col);
			const int cgi = to_cgi (col);
			if (mti < 0 || cgi < 0) {
				continue;
			}

			if (is_note_type (col)) {
				const TrackerColumn::NoteType note_type = get_note_type (col);
				if (note_type == TrackerColumn::NoteType::NOTE ||
				    note_type == TrackerColumn::NoteType::SEPARATOR) {
					continue;
				}

				int mri_top, mri_bottom;
				NotePtr on_top, off_top, on_bottom, off_bottom;
				double value_top, value_bottom;
				if (!note_interpolation_value (top_row_idx, col, mti, cgi, note_type,
				                               mri_top, on_top, off_top, value_top) ||
				    !note_interpolation_value (bottom_row_idx, col, mti, cgi, note_type,
				                               mri_bottom, on_bottom, off_bottom, value_bottom)) {
					continue;
				}

				struct NoteDelayEdit {
					int row_idx;
					int mri;
					NotePtr on_note;
					NotePtr off_note;
					int value;
				};
				std::vector<NoteDelayEdit> delay_edits;

				for (int row_idx = top_row_idx + 1; row_idx < bottom_row_idx; ++row_idx) {
					int mri;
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
					int mri_top, mri_bottom;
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

					for (int row_idx = top_row_idx + 1; row_idx < bottom_row_idx; ++row_idx) {
						int mri;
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
					int mri_top, mri_bottom;
					int delay_top, delay_bottom;
					if (!automation_interpolation_delay (top_row_idx, col, mti, cgi, id_param,
					                                     mri_top, delay_top) ||
					    !automation_interpolation_delay (bottom_row_idx, col, mti, cgi, id_param,
					                                     mri_bottom, delay_bottom)) {
						continue;
					}

					for (int row_idx = top_row_idx + 1; row_idx < bottom_row_idx; ++row_idx) {
						int mri, delay;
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

int
Grid::get_time_width () const
{
	return time_column->get_width ();
}

int
Grid::get_track_width (int mti) const
{
	int width = 0;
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
	if (right_padding_columns[mti]->get_visible ()) {
		width += right_padding_columns[mti]->get_width ();
	}
	return width;
}

int
Grid::get_right_padding_width (int mti) const
{
	return right_padding_columns[mti]->get_visible () ?
		right_padding_columns[mti]->get_width () : 0;
}

int
Grid::get_track_separator_width () const
{
	return TRACK_SEPARATOR_WIDTH;
}

std::vector<std::pair<int, int> >
Grid::track_x_ranges () const
{
	std::vector<std::pair<int, int> > ranges;
	ranges.reserve (pattern.tps.size ());

	int x = 0;
	for (size_t mti = 0; mti < pattern.tps.size (); ++mti) {
		const int left = x;

		if (region_name_columns[mti]->get_visible ()) {
			x += region_name_columns[mti]->get_width ();
		}
		for (size_t cgi = 0; cgi < note_columns[mti].size (); cgi++) {
			if (note_columns[mti][cgi]->get_visible ()) {
				x += note_columns[mti][cgi]->get_width ();
			}
			if (channel_columns[mti][cgi]->get_visible ()) {
				x += channel_columns[mti][cgi]->get_width ();
			}
			if (velocity_columns[mti][cgi]->get_visible ()) {
				x += velocity_columns[mti][cgi]->get_width ();
			}
			if (delay_columns[mti][cgi]->get_visible ()) {
				x += delay_columns[mti][cgi]->get_width ();
			}
			if (note_separator_columns[mti][cgi]->get_visible ()) {
				x += note_separator_columns[mti][cgi]->get_width ();
			}
		}
		for (size_t cgi = 0; cgi < automation_columns[mti].size (); cgi++) {
			if (automation_columns[mti][cgi]->get_visible ()) {
				x += automation_columns[mti][cgi]->get_width ();
			}
			if (automation_delay_columns[mti][cgi]->get_visible ()) {
				x += automation_delay_columns[mti][cgi]->get_width ();
			}
			if (automation_separator_columns[mti][cgi]->get_visible ()) {
				x += automation_separator_columns[mti][cgi]->get_width ();
			}
		}
		if (right_padding_columns[mti]->get_visible ()) {
			x += right_padding_columns[mti]->get_width ();
		}

		ranges.push_back (std::make_pair (left, x));

		if (mti < track_separator_columns.size () &&
		    track_separator_columns[mti]->get_visible ()) {
			x += track_separator_columns[mti]->get_width ();
		}
	}

	return ranges;
}

std::string
Grid::get_name (int mti, const IDParameter& id_param, bool shorten) const
{
	std::string long_name = pattern.get_name (mti, id_param);
	size_t tl = 7;               // target length
	return shorten ? PBD::short_version(long_name, tl) : long_name;
}

void
Grid::set_param_enabled (int mti, const IDParameter& id_param, bool enabled)
{
	pattern.set_param_enabled (mti, id_param, enabled);
}

bool
Grid::is_param_enabled (int mti, const IDParameter& id_param) const
{
	return pattern.is_param_enabled (mti, id_param);
}

Pango::AttrList
Grid::char_underline (int ul_idx) const
{
	Pango::Attribute ul_attr = Pango::Attribute::create_attr_underline (Pango::UNDERLINE_LOW);
	ul_attr.set_start_index (ul_idx);
	ul_attr.set_end_index (ul_idx + 1);
	Pango::AttrList attributes;
	attributes.insert (ul_attr);
	return attributes;
}

std::pair<std::string, Pango::AttrList>
Grid::underlined_value (int val) const
{
	return underlined_value (TrackerUtils::num_to_string (val, base (), precision ()));
}

std::pair<std::string, Pango::AttrList>
Grid::underlined_value (float val) const
{
	return underlined_value (TrackerUtils::num_to_string (val, base (), precision ()));
}

std::pair<std::string, Pango::AttrList>
Grid::underlined_value (const std::string& val_str) const
{
	std::string padded_val_str = TrackerUtils::pad (val_str, current_pos);
	size_t point_pos = TrackerUtils::point_position (padded_val_str);
	int ul_idx = point_pos - current_pos - (current_pos < 0 ? 0 : 1);
	return make_pair (padded_val_str, char_underline (ul_idx));
}

bool
Grid::is_int_param (int mti, int mri, const IDParameter& id_param) const
{
	return pattern.is_integer (mti, mri, id_param);
}

void
Grid::parameter_changed (std::string const& p)
{
	if (p == "vkeybd-layout") {
		read_keyboard_layout ();
	} else if (p == "font-scale") {
		// Defer: reset_dpi() updates the font resolution right after the
		// parameter signal, so measuring now would use stale metrics.
		queue_row_height_sync ();
	} else if (p == "tracker font") {
		apply_cell_font ();
		queue_row_height_sync ();
	}
}

void
Grid::color_changed ()
{
	read_colors ();
}

void
Grid::scroll_to_current_row ()
{
	if (!model || current_path.empty () || current_row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	if (stationary ()) {
		// Center the current row.  GTK clamps the destination, so the first
		// and last rows stay at the top/bottom, and nothing scrolls when the
		// whole grid fits in the viewport.
		scroll_to_row (current_path, 0.5);
	} else {
		scroll_to_row (current_path);
	}
}

void
Grid::scroll_to_current_col ()
{
	if (!current_col) {
		return;
	}

	Gtk::Adjustment* hadj = tracker_editor.scroller.get_hadjustment ();
	if (!hadj) {
		return;
	}

	// The cell's x/width are in content coordinates; the adjustment value is
	// the content x currently at the left edge of the viewport.
	Gdk::Rectangle cell_rect;
	get_cell_area (current_path, *current_col, cell_rect);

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

std::string
Grid::to_string (const std::string& indent) const
{
	std::stringstream ss;

	std::string indent1 = indent + "  ";
	std::string indent2 = indent + "    ";
	// TODO: add more attributes

	// col2params
	ss << indent << "col2params:";
	for (unsigned mti = 0; mti != col2params.size(); ++mti) {
		ss << std::endl << indent1 << "col2params[" << mti << "]:";
		for (const auto& cip : col2params[mti].left) {
			ss << std::endl << indent2 << "id_param[col=" << cip.first << "] = "
			   << "(id=" << cip.second.first.to_s () << ", param=" << cip.second.second << ")";
		}
	}
	return ss.str ();
}

/////////////////////
// Edit Pattern    //
/////////////////////

int
Grid::to_row_index (const std::string& path_str) const
{
	return to_row_index (to_path (path_str));
}

int
Grid::to_row_index (const TreeModel::Path& path) const
{
	if (path.empty())
		return BasePattern::INVALID_ROW;
	return path.front ();
}

Gtk::TreeModel::Path
Grid::to_path (const std::string& path_str) const
{
	return TreeModel::Path (path_str);
}

Gtk::TreeModel::Path
Grid::to_path (int row_idx) const
{
	return TreeModel::Path (1U, row_idx);
}

int
Grid::get_row_offset (int mti, int mri) const
{
	return pattern.row_offset[mti] + pattern.tps[mti]->midi_track_pattern ()->row_offset[mri];
}

int
Grid::get_row_size (int mti, int mri) const
{
	return pattern.midi_region_pattern (mti, mri).nrows;
}

Gtk::TreeModel::Row
Grid::to_row (int row_idx) const
{
	if (!model || row_idx < 0) {
		return Gtk::TreeModel::Row ();
	}

	// Gtk::ListStore stores its rows in a GSequence, so get_iter() is
	// O(log n) rather than the O(n) std::advance() over the whole model
	// that this used to do.  The gtkmm wrapper ignores the underlying
	// gboolean, so check the iterator itself: TreeIter::operator bool ()
	// verifies the stamp and the end flag.
	Gtk::TreeModel::iterator iter = model->get_iter (to_path (row_idx));
	if (!iter) {
		return Gtk::TreeModel::Row ();
	}

	return *iter;
}

int
Grid::to_col_index (const TreeViewColumn* col)
{
	const std::vector<TreeViewColumn*>& cols = (std::vector<TreeViewColumn*>)get_columns ();

	for (int i = 0; i < (int)cols.size (); i++) {
		if (cols[i] == col) {
			return i;
		}
	}

	return BasePattern::INVALID_COL;
}

Gtk::TreeViewColumn*
Grid::to_col (int col_idx)
{
	return get_column (col_idx);
}

const Gtk::TreeViewColumn*
Grid::to_col (int col_idx) const
{
	return get_column (col_idx);
}

bool
Grid::is_note_displayable (int row_idx, int mti, int mri, int cgi) const
{
	return pattern.is_note_displayable (row_idx, mti, mri, cgi);
}

bool
Grid::is_automation_displayable (int row_idx, int mti, int mri, int cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	return is_automation_displayable (row_idx, mti, mri, id_param);
}

bool
Grid::is_automation_displayable (int row_idx, int mti, int mri, const IDParameter& id_param) const
{
	return pattern.is_automation_displayable (row_idx, mti, mri, id_param);
}

NotePtr
Grid::get_on_note (const std::string& path, int mti, int cgi) const
{
	return get_on_note (to_path (path), mti, cgi);
}

NotePtr
Grid::get_on_note (const TreeModel::Path& path, int mti, int cgi) const
{
	return get_on_note (to_row_index (path), mti, cgi);
}

NotePtr
Grid::get_on_note (int row_idx, int mti, int cgi) const
{
	return pattern.on_note (row_idx, mti, pattern.to_mri (row_idx, mti), cgi);
}

NotePtr
Grid::get_off_note (const std::string& path_str, int mti, int cgi) const
{
	return get_off_note (to_path (path_str), mti, cgi);
}

NotePtr
Grid::get_off_note (const TreeModel::Path& path, int mti, int cgi) const
{
	return get_off_note (to_row_index (path), mti, cgi);
}

NotePtr
Grid::get_off_note (int row_idx, int mti, int cgi) const
{
	return pattern.off_note (row_idx, mti, pattern.to_mri (row_idx, mti), cgi);
}

int
Grid::get_on_note_delay (NotePtr on_note, int row_idx, int mti, int mri) const
{
	return pattern.region_relative_delay_ticks (on_note->time (), row_idx, mti, mri);
}

int
Grid::get_off_note_delay (NotePtr off_note, int row_idx, int mti, int mri) const
{
	return pattern.region_relative_delay_ticks (off_note->end_time (), row_idx, mti, mri);
}

NotePtr
Grid::get_note (int row_idx, int mti, int cgi) const
{
	return get_note (to_path (row_idx), mti, cgi);
}

NotePtr
Grid::get_note (const std::string& path_str, int mti, int cgi) const
{
	return get_note (to_path (path_str), mti, cgi);
}

NotePtr
Grid::get_note (const TreeModel::Path& path, int mti, int cgi) const
{
	NotePtr on_note = get_on_note (path, mti, cgi);
	if (on_note) {
		return on_note;
	}
	return get_off_note (path, mti, cgi);
}

bool
Grid::has_note (const TreeModel::Path& path, int mti, int cgi) const
{
	return get_note (path, mti, cgi) != 0;
}

void
Grid::editing_note_started (CellEditable* ed, const std::string& path, int mti, int cgi)
{
	edit_col = note_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_note_channel_started (CellEditable* ed, const std::string& path, int mti, int cgi)
{
	edit_col = note_channel_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_note_velocity_started (CellEditable* ed, const std::string& path, int mti, int cgi)
{
	edit_col = note_velocity_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_note_delay_started (CellEditable* ed, const std::string& path, int mti, int cgi)
{
	edit_col = note_delay_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_automation_started (CellEditable* ed, const std::string& path, int mti, int cgi)
{
	edit_col = automation_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_automation_delay_started (CellEditable* ed, const std::string& path, int mti, int cgi)
{
	edit_col = automation_delay_colnum (mti, cgi);
	editing_started (ed, path, mti, cgi);
}

void
Grid::editing_started (CellEditable* ed, const std::string& path, int mti, int cgi)
{
	edit_path = TreePath (path);
	edit_row_idx = to_row_index (edit_path);
	edit_mti = mti;
	edit_mtp = pattern.tps[edit_mti].get ();
	edit_mri = pattern.to_mri (edit_row_idx, edit_mti);
	edit_cgi = cgi;
	editing_editable = ed;

	// Numeric cells are decorated with trailing spaces for decimal alignment.
	// Do not show those spaces in the inline editor.
	if (Gtk::Entry* entry = dynamic_cast<Gtk::Entry*> (ed)) {
		const std::string text = entry->get_text ();
		const size_t end = text.find_last_not_of (' ');
		const std::string trimmed = end == std::string::npos ? std::string () : text.substr (0, end + 1);
		if (trimmed != text) {
			entry->set_text (trimmed);
			entry->select_region (0, -1);
		}
	}

	// For now set the current cursor to the edit cursor
	current_mti = mti;
}

void
Grid::clear_editables ()
{
	edit_path.clear ();
	edit_row_idx = BasePattern::INVALID_ROW;
	edit_col = BasePattern::INVALID_COL;
	edit_mti = -1;
	edit_mtp = 0;
	edit_mri = -1;
	edit_cgi = BasePattern::INVALID_CGI;
	editing_editable = 0;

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
	set_note_text (edit_row_idx, edit_mti, edit_mri, edit_cgi, text);
	clear_editables ();
}

void
Grid::set_note_text (int row_idx, int mti, int mri, int cgi, const std::string& text)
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
Grid::remove_on_notes_update_cmd (int row_idx, int mti, int mri, int cgi, MidiModel::NoteDiffCommand* cmd)
{
	RowToNotesRange on_rng = pattern.on_notes_range (row_idx, mti, mri, cgi);
	for (; on_rng.first != on_rng.second; ++on_rng.first) {
		cmd->remove (on_rng.first->second);
	}
}

NotePtr
Grid::add_new_note (int mti, int mri, int cgi, Temporal::Beats start, Temporal::Beats length,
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
Grid::set_on_note (int row_idx, int mti, int mri, int cgi, uint8_t pitch)
{
	uint8_t channel = tracker_editor.main_toolbar.channel_spinner.get_value_as_int () - 1;
	uint8_t velocity = tracker_editor.main_toolbar.velocity_spinner.get_value_as_int ();
	return set_on_note (row_idx, mti, mri, cgi, pitch, channel, velocity);
}

std::pair<uint8_t, uint8_t>
Grid::set_on_note (int row_idx, int mti, int mri, int cgi, uint8_t pitch, uint8_t ch, uint8_t vel)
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
Grid::set_off_note (int row_idx, int mti, int mri, int cgi)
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
Grid::delete_note (int row_idx, int mti, int mri, int cgi)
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
	set_note_channel_text (edit_row_idx, edit_mti, edit_mri, edit_cgi, text);
	clear_editables ();
}

void
Grid::set_note_channel_text (int row_idx, int mti, int mri, int cgi, const std::string& text)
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
Grid::set_note_channel (int mti, int mri, NotePtr note, int ch)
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
	set_note_velocity_text (edit_row_idx, edit_mti, edit_mri, edit_cgi, text);
	clear_editables ();
}

void
Grid::set_note_velocity_text (int row_idx, int mti, int mri, int cgi, const std::string& text)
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
Grid::set_note_velocity (int mti, int mri, NotePtr note, int vel)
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
	set_note_delay_text (edit_row_idx, edit_mti, edit_mri, edit_cgi, text);
	clear_editables ();
}

void
Grid::set_note_delay_text (int row_idx, int mti, int mri, int cgi, const std::string& text)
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
Grid::set_note_delay (int row_idx, int mti, int mri, int cgi, int delay)
{
	NotePtr on_note = get_on_note (row_idx, mti, cgi);
	NotePtr off_note = get_off_note (row_idx, mti, cgi);
	char const* opname = _("change note delay");
	MidiModel::NoteDiffCommand* cmd = pattern.midi_model (mti, mri)->new_note_diff_command (opname);
	set_note_delay_update_cmd (on_note,  off_note, row_idx, mti, mri, delay, cmd);
	apply_command (mti, mri, cmd);
}

void
Grid::set_note_delay_update_cmd (NotePtr on_note,  NotePtr off_note, int row_idx, int mti, int mri, int delay, MidiModel::NoteDiffCommand* cmd)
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
Grid::note_interpolation_value (int row_idx, const Gtk::TreeViewColumn* col,
                                int mti, int cgi,
                                TrackerColumn::NoteType note_type,
                                int& mri, NotePtr& on_note, NotePtr& off_note,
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
Grid::set_interpolated_note_value (int row_idx, int mti, int mri, int cgi,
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
Grid::automation_interpolation_value (int row_idx, const Gtk::TreeViewColumn* col,
                                      int mti, int cgi, const IDParameter& id_param,
                                      int& mri, bool& has_event, double& value)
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
Grid::automation_interpolation_delay (int row_idx, const Gtk::TreeViewColumn* col,
                                      int mti, int cgi, const IDParameter& id_param,
                                      int& mri, int& delay)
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
Grid::play_note (int mti, uint8_t pitch)
{
	uint8_t ch = tracker_editor.main_toolbar.channel_spinner.get_value_as_int () - 1;
	uint8_t vel = tracker_editor.main_toolbar.velocity_spinner.get_value_as_int ();
	play_note (mti, pitch, ch, vel);
}

void
Grid::play_note (int mti, uint8_t pitch, uint8_t ch, uint8_t vel)
{
	uint8_t event[3];
	event[0] = (MIDI_CMD_NOTE_ON | ch);
	event[1] = pitch;
	event[2] = vel;
	send_live_midi_event (mti, event);

	pressed_keys_pitch_to_channel[pitch] = ch;
}

void
Grid::release_note (int mti, uint8_t pitch)
{
	uint8_t event[3];
	std::map<uint8_t, uint8_t>::iterator it = pressed_keys_pitch_to_channel.find(pitch);
	bool is_present = it != pressed_keys_pitch_to_channel.end();
	uint8_t ch = is_present ? it->second : (tracker_editor.main_toolbar.channel_spinner.get_value_as_int () - 1);
	_note_tracker.remove (pitch, ch);
	event[0] = (MIDI_CMD_NOTE_OFF | ch);
	event[1] = pitch;
	event[2] = 0;
	send_live_midi_event (mti, event);

	if (is_present)
		pressed_keys_pitch_to_channel.erase (it);
}

void
Grid::send_live_midi_event (int mti, const uint8_t* buf)
{
	// Only a MIDI track can emit live events; on an audio track pattern
	// midi_track () is null (and the cursor can sit on such a track's
	// automation cells, from where playing a note is still possible).
	if (mti < 0 || mti >= (int) pattern.tps.size () || !pattern.tps[mti]->is_midi_track_pattern ()) {
		return;
	}

	pattern.tps[mti]->midi_track ()->write_immediate_event (Evoral::LIVE_MIDI_EVENT, 3, buf);
}

void
Grid::show_preview_row (int row_idx)
{
	Gtk::TreeModel::Row row = to_row (row_idx);

	if (!row) {
		return;
	}

	_preview_row_idx = row_idx;
	redisplay_row_background_color (row, row_idx, preview_row_color_str);
}

void
Grid::hide_preview_row ()
{
	if (_preview_row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	int const row_idx = _preview_row_idx;
	_preview_row_idx = BasePattern::INVALID_ROW;

	Gtk::TreeModel::Row row = to_row (row_idx);

	if (!row) {
		return;
	}

	/* Restore the normal (beat/bar) background of the row, then the current
	 * row colour, the cursor cell and any subgrid selection that the repaint
	 * above may have wiped.
	 */
	redisplay_row_background (row, row_idx);

	if (row_idx == current_row_idx) {
		redisplay_current_row_background ();
		redisplay_current_cursor ();
	}

	redisplay_selection ();
}

void
Grid::preview_row ()
{
	if (!tracker_editor.session) {
		return;
	}

	// Stop whatever a previous preview may still have scheduled or sounding,
	// so that pressing the shortcut again starts the row afresh.
	end_row_preview ();

	// The cursor position and the note lookups below read from the pattern,
	// so make sure a redisplay coalesced from a recent edit has been applied.
	flush_pending_redisplay ();

	if (!is_current_row_defined ()) {
		return;
	}

	int const row_idx = current_row_idx;

	// The time span of the row, and where each note falls inside it, are
	// derived from the tempo map, so tempo changes are honoured.
	samplepos_t const row_start = pattern.sample_at_row (row_idx);
	samplepos_t const row_end = pattern.sample_at_row (row_idx + 1);
	samplepos_t const row_len = row_end - row_start;

	if (row_len <= 0) {
		return;
	}

	double const sample_rate = tracker_editor.session->sample_rate ();

	// Number of notes actually scheduled, to know whether anything is going
	// to be heard (and thus whether the row should light up at all).
	size_t scheduled = 0;

	// Play everything visible on this row.  Iterating over the allocated
	// note columns and testing their visibility means hidden note columns
	// (disabled track, "visible note" button off, non-MIDI track) are
	// skipped, which matches what the user actually sees.
	for (size_t mti = 0; mti < note_colnums.size () && mti < pattern.tps.size (); ++mti) {

		TrackPattern* tp = pattern.tps[mti].get ();

		if (!tp->enabled || !tp->is_midi_track_pattern ()) {
			continue;
		}

		int const mri = pattern.to_mri (row_idx, mti);
		if (mri < 0) {
			// No region of that track covers this row
			continue;
		}

		MidiNotesPattern const & mnp (pattern.midi_notes_pattern (mti, mri));

		for (size_t cgi = 0; cgi < note_colnums[mti].size () && cgi < mnp.on_notes.size (); ++cgi) {

			if (!is_visible (note_colnums[mti][cgi])) {
				continue;
			}

			// All the notes displayed in that cell, not just the first one:
			// a cell that shows *** can hold several simultaneous notes.
			RowToNotesRange const notes = pattern.on_notes_range (row_idx, mti, mri, cgi);

			for (RowToNotes::const_iterator n = notes.first; n != notes.second; ++n) {

				NotePtr const & note (n->second);

				// Offsets of the note relative to the start of the row, taken
				// from its actual time rather than from the row it happens to
				// be displayed on: this is what the delay column shows.
				int const on_ticks = (int) pattern.region_relative_delay_ticks (note->time (), row_idx, mti, mri);
				int const off_ticks = (int) pattern.region_relative_delay_ticks (note->end_time (), row_idx, mti, mri);

				samplepos_t on_offset = pattern.sample_at_row (row_idx, on_ticks) - row_start;
				samplepos_t off_offset = pattern.sample_at_row (row_idx, off_ticks) - row_start;

				if (on_offset < 0) {
					// The note is displayed on this row but starts slightly
					// before it: play it right away.
					on_offset = 0;
				}

				// Nothing outlives the row: notes held beyond it are released
				// when the row ends.
				if (off_offset > row_len) {
					off_offset = row_len;
				}

				if (on_offset >= row_len || off_offset <= on_offset) {
					// Outside the row, or no audible length
					continue;
				}

				PreviewNote pn;
				pn.mti = mti;
				pn.pitch = note->note ();
				pn.channel = note->channel ();
				pn.velocity = note->velocity ();

				schedule_preview_note (pn,
				                       1000.0 * (double) on_offset / sample_rate,
				                       1000.0 * (double) off_offset / sample_rate);
				scheduled++;
			}
		}
	}

	if (scheduled == 0) {
		return;
	}

	// Light up the row for the duration of the audition.
	show_preview_row (row_idx);

	// End the audition (and with it the highlight) when the row is over.  All
	// note-offs scheduled above happen at or before that point, and the last
	// timer created wins when two of them fall on the same millisecond, so
	// this one runs last.
	_preview_connections.push_back (
		Glib::signal_timeout ().connect ([this] () { end_row_preview (); return false; },
		                                 (guint) (1000.0 * (double) row_len / sample_rate + 0.5)));
}

void
Grid::schedule_preview_note (PreviewNote const & pn, double on_ms, double off_ms)
{
	if (on_ms <= 0.0) {
		start_preview_note (pn);
	} else {
		_preview_connections.push_back (
			Glib::signal_timeout ().connect ([this, pn] () { start_preview_note (pn); return false; },
			                                 (guint) (on_ms + 0.5)));
	}

	_preview_connections.push_back (
		Glib::signal_timeout ().connect ([this, pn] () { stop_preview_note (pn); return false; },
		                                 (guint) (off_ms + 0.5)));
}

void
Grid::start_preview_note (PreviewNote const & pn)
{
	uint8_t event[3];

	event[0] = (MIDI_CMD_NOTE_ON | pn.channel);
	event[1] = pn.pitch;
	event[2] = pn.velocity;
	send_live_midi_event (pn.mti, event);

	_preview_notes.push_back (pn);
}

void
Grid::stop_preview_note (PreviewNote const & pn)
{
	for (std::vector<PreviewNote>::iterator i = _preview_notes.begin (); i != _preview_notes.end (); ++i) {
		if (i->mti == pn.mti && i->pitch == pn.pitch && i->channel == pn.channel) {
			_preview_notes.erase (i);
			break;
		}
	}

	uint8_t event[3];

	event[0] = (MIDI_CMD_NOTE_OFF | pn.channel);
	event[1] = pn.pitch;
	event[2] = 0;
	send_live_midi_event (pn.mti, event);
}

void
Grid::end_row_preview ()
{
	for (std::vector<sigc::connection>::iterator c = _preview_connections.begin (); c != _preview_connections.end (); ++c) {
		c->disconnect ();
	}
	_preview_connections.clear ();

	for (std::vector<PreviewNote>::const_iterator i = _preview_notes.begin (); i != _preview_notes.end (); ++i) {
		uint8_t event[3];

		event[0] = (MIDI_CMD_NOTE_OFF | i->channel);
		event[1] = i->pitch;
		event[2] = 0;
		send_live_midi_event (i->mti, event);
	}
	_preview_notes.clear ();

	hide_preview_row ();
}

void
Grid::set_current_cursor (int row_idx, TreeViewColumn* col, bool set_playhead, bool range_select_allowed)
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
	// registered at current_col_idx.  This catches a stale pointer left over
	// from a schema rebuild even if some future code path forgets to
	// invalidate it.
	return current_col != 0 &&
		current_col_idx != BasePattern::INVALID_COL &&
		to_col (current_col_idx) == current_col;
}

bool
Grid::is_current_cursor_defined ()
{
	return is_current_col_defined () && is_cell_defined (current_path, current_col);
}

void
Grid::set_current_row (int row_idx, bool set_playhead)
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
	// Never store such a path: current_path must always address an existing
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
	redisplay_row_background (current_row, current_row_idx);

	// Unset underline over previous cursor
	unset_underline_current_step_edit_cell ();

	// Update current row
	current_path = path;
	current_row_idx = path_row_idx;

	current_beats = pattern.beats_at_row (current_row_idx);
	current_row = to_row (current_row_idx);

	// Display current row background color
	redisplay_current_row_background ();

	// Readjust scroller
	scroll_to_current_row ();

	// Update playhead accordingly
	if (set_playhead && tracker_editor.main_toolbar.playhead ()) {
		clock_pos = Temporal::timepos_t (pattern.sample_at_row (current_row_idx));
		skip_follow_playhead.push (current_row_idx);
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
	previous_tp = current_tp;

	// Update current col
	current_col = col;
	current_col_idx = to_col_index (col);

	// Update current mti, mtp, cgi and types
	current_mti = to_mti (col);
	current_tp = pattern.tps[current_mti].get ();
	current_mri = pattern.to_mri (current_row_idx, current_mti);
	current_cgi = to_cgi (col);
	current_note_type = get_note_type (col);
	current_automation_type = get_automation_type (col);
	current_is_note_type = is_note_type (col);

	// Update selected track and step editor
	if (previous_tp != current_tp) {
		select_current_track();
		unset_step_editing_previous_track ();
		set_step_editing_current_track ();

		if (tracker_editor.grid_header) {
			tracker_editor.grid_header->set_selected_track (current_tp);
		}
		queue_draw ();
	}

	// Now display current row cursor background colors
	redisplay_current_cursor ();

	// Set underline
	set_underline_current_step_edit_cell ();
}

bool
Grid::is_current_row_defined ()
{
	return 0 <= current_row_idx;
}

void
Grid::set_current_pos (int min_pos, int max_pos)
{
	int position = tracker_editor.main_toolbar.position;
	current_pos = TrackerUtils::clamp (position, min_pos, max_pos);
}

void
Grid::set_selector (const TreeModel::Path& path, const TreeViewColumn* col, bool range_select_allowed)
{
	int row_idx = to_row_index (path);
	int col_idx = to_col_index (col);
	if (range_select_allowed && is_range_select_modifier_down ()) {
		_subgrid_selector.set_destination (row_idx, col_idx);
	} else {
		_subgrid_selector.set_source (row_idx, col_idx);
	}
	redisplay_selection ();
	tracker_editor.main_toolbar.update_interpolate_sensitivity ();
}

IDParameter
Grid::get_id_param (int mti, int cgi) const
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

int
Grid::to_cgi (int mti, const PBD::ID& id, const Evoral::Parameter& param) const
{
	IDParameter id_param (id, param);
	return to_cgi (mti, id_param);
}

int
Grid::to_cgi (int mti, const IDParameter& id_param) const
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
Grid::automation_edited (const std::string& path, const std::string& text)
{
	set_automation_value_text (edit_row_idx, edit_mti, edit_mri, edit_cgi, text);
	clear_editables ();
}

std::vector<Temporal::BBT_Time>
Grid::get_automation_bbt_seq (int rowi, int mti, int mri, const IDParameter& id_param) const
{
	return pattern.get_automation_bbt_seq (rowi, mti, mri, id_param);
}

std::pair<double, bool>
Grid::get_automation_value (int row_idx, int mti, int mri, int cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	return pattern.get_automation_value (row_idx, mti, mri, id_param);
}

bool
Grid::has_automation_value (int row_idx, int mti, int mri, int cgi) const
{
	return get_automation_value (row_idx, mti, mri, cgi).second;
}

std::vector<double>
Grid::get_automation_value_seq (int rowi, int mti, int mri, const IDParameter& id_param) const
{
	return pattern.get_automation_value_seq (rowi, mti, mri, id_param);
}

double
Grid::get_automation_interpolation_value (int row_idx, int mti, int mri, int cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	return get_automation_interpolation_value (row_idx, mti, mri, id_param);
}

double
Grid::get_automation_interpolation_value (int row_idx, int mti, int mri, const IDParameter& id_param) const
{
	return pattern.get_automation_interpolation_value (row_idx, mti, mri, id_param);
}

void
Grid::set_automation_value_text (int row_idx, int mti, int mri, int cgi, const std::string& text)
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
Grid::set_automation_value (int row_idx, int mti, int mri, int cgi, double val)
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
Grid::delete_automation_value (int row_idx, int mti, int mri, int cgi)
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
Grid::get_automation_delay_seq (int rowi, int mti, int mri, const IDParameter& id_param) const
{
	return pattern.get_automation_delay_seq (rowi, mti, mri, id_param);
}

void
Grid::automation_delay_edited (const std::string& path, const std::string& text)
{
	set_automation_delay_text (edit_row_idx, edit_mti, edit_mri, edit_cgi, text);
	clear_editables ();
}

std::pair<int, bool>
Grid::get_automation_delay (int row_idx, int mti, int mri, int cgi) const
{
	// Find the parameter to automate
	IDParameter id_param = get_id_param (mti, cgi);
	return pattern.get_automation_delay (row_idx, mti, mri, id_param);
}

bool
Grid::has_automation_delay (int row_idx, int mti, int mri, int cgi) const
{
	return get_automation_delay (row_idx, mti, mri, cgi).second;
}

void
Grid::set_automation_delay (int row_idx, int mti, int mri, int cgi, int delay)
{
	IDParameter id_param = get_id_param (mti, cgi);
	return pattern.set_automation_delay (delay, row_idx, mti, mri, id_param);
}

void
Grid::delete_automation_delay (int row_idx, int mti, int mri, int cgi)
{
	if (has_automation_delay (row_idx, mti, mri, cgi)) {
		set_automation_delay (row_idx, mti, mri, cgi, 0);
	}
}

void
Grid::set_automation_delay_text (int row_idx, int mti, int mri, int cgi, const std::string& text)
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
	// if (delay < edit_mtp->delay_ticks_min () || edit_mtp->delay_ticks_max () < delay) {
	// 	return;
	// }

	// Can edit
	set_automation_delay (row_idx, mti, mri, cgi, delay);
}

double
Grid::lower (int row_idx, int mti, const IDParameter& id_param) const
{
	return pattern.tps[mti]->lower (row_idx, id_param);
}

double
Grid::upper (int row_idx, int mti, const IDParameter& id_param) const
{
	return pattern.tps[mti]->upper (row_idx, id_param);
}

void
Grid::apply_command (int mti, int mri, MidiModel::NoteDiffCommand* cmd)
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

void
Grid::follow_playhead (Temporal::timepos_t pos)
{
	if (skip_follow_playhead.empty()) { // Do not skip
		if (pattern.position <= pos && pos < pattern.end && pos != clock_pos) {
			int row_idx = pattern.row_at_time (pos);
			if (row_idx != current_row_idx) {
				if (is_cell_defined (row_idx, current_col)) {
					set_current_cursor (row_idx, current_col, false, false);
				} else {
					set_current_row (row_idx, false);
				}
			}
		}
		clock_pos = pos;
	} else { // Skip
		skip_follow_playhead.pop ();
	}
}

const std::string&
Grid::mk_note_blank () const
{
	static const std::string s (4, blank_char);
	return s;
}

const std::string&
Grid::mk_ch_blank () const
{
	static const std::string hex (1, blank_char);
	static const std::string dec (2, blank_char);
	return is_hex () ? hex : dec;
}

const std::string&
Grid::mk_vel_blank () const
{
	static const std::string hex (2, blank_char);
	static const std::string dec (3, blank_char);
	return is_hex () ? hex : dec;
}

const std::string&
Grid::mk_delay_blank () const
{
	static const std::string hex (HEX_DELAY_DIGITS, blank_char);
	static const std::string dec (DEC_DELAY_DIGITS, blank_char);
	return is_hex () ? hex : dec;
}

const std::string&
Grid::mk_automation_blank () const
{
	static const std::string hex (3, blank_char);
	static const std::string dec (4, blank_char);
	return is_hex () ? hex : dec;
}

bool
Grid::skip_note_stars (int row_idx, int mti, int mri, int cgi) const
{
	return !is_note_displayable (row_idx, mti, mri, cgi)
		and !tracker_editor.main_toolbar.overwrite_star ();
}

bool
Grid::skip_automation_stars (int row_idx, int mti, int mri, int cgi) const
{
	return !is_automation_displayable (row_idx, mti, mri, cgi)
		and !tracker_editor.main_toolbar.overwrite_star ();
}

bool
Grid::is_blank (const std::string& str)
{
	/* No value in this cell.  Undefined cells (outside a region, or in an
	 * inter-region gap) are rendered with an empty string, and defined but
	 * empty cells with a string of blank_char.  Both must count as blank,
	 * otherwise the step-edit underline code would treat the empty string as
	 * a number and pad it into "0" when the cursor lands on such a cell.
	 */
	return str.empty () || str.back () == blank_char;
}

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

	int row_idx = to_row_index (path);
	int mti = to_mti (col);
	int mri = to_mri (path, col);
	int cgi = to_cgi (col);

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
Grid::time_tooltip_msg (int row_idx) const
{
	if (!pattern.earliest_tp) {
		return std::string ();
	}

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
Grid::on_note_tooltip_msg (NotePtr on_note, const MidiNotesPattern& mnp, int row_idx, int mti, int mri)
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
Grid::off_note_tooltip_msg (NotePtr off_note, const MidiNotesPattern& mnp, int row_idx, int mti, int mri)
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
Grid::note_tooltip_msg (int row_idx, int mti, int mri, int cgi)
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
Grid::automation_tooltip_msg (int row_idx, int mti, int mri, int cgi)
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

void
Grid::connect_events ()
{
	if (!tracker_editor._first) {
		return;
	}

	// Connect to key press events
	signal_key_press_event ().connect (sigc::mem_fun (*this, &Grid::key_press), false);
	signal_key_release_event ().connect (sigc::mem_fun (*this, &Grid::key_release), false);

	// Connect to mouse button events
	signal_button_press_event ().connect (sigc::mem_fun (*this, &Grid::mouse_button_event), false);

	// Clicking the frozen time column moves the cursor row, without
	// touching the current column.
	time_view.signal_button_press_event ().connect (sigc::mem_fun (*this, &Grid::time_view_button_event), false);
	// Scroll event is disabled for now because it doesn't work properly
	// signal_scroll_event ().connect (sigc::mem_fun (*this, &Grid::scroll_event), false);

	if (tracker_editor.main_toolbar.playhead ())
		connect_clock ();
}

void
Grid::setup_tree_view ()
{
	if (!tracker_editor._first) {
		return;
	}

	set_headers_visible (true);
	set_rules_hint (true);
	set_grid_lines (TREE_VIEW_GRID_LINES_BOTH);
	get_selection ()->set_mode (SELECTION_NONE);
	set_enable_search (false);

	// Mirror the grid's settings on the frozen time view so its rows stay
	// pixel-aligned when the two views scroll together vertically.
	time_view.set_headers_visible (true);
	time_view.set_rules_hint (true);
	time_view.set_grid_lines (TREE_VIEW_GRID_LINES_BOTH);
	time_view.get_selection ()->set_mode (SELECTION_NONE);
	time_view.set_enable_search (false);
}

void
Grid::setup_time_column ()
{
	if (time_column) {
		return;
	}

	time_column = std::make_unique<TreeViewColumn> (_("Time"), columns->time);
	Gtk::CellRenderer* time_cellrenderer = time_column->get_first_cell_renderer ();

	// Link to color attributes
	time_column->add_attribute (time_cellrenderer->property_cell_background (), columns->_time_background_color);

	time_view.append_column (*time_column);
}

void
Grid::setup_data_columns ()
{
	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		if (mti < gain_columns.size ()) {
			redisplay_track_separator (mti);
			continue;
		}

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

		setup_right_padding_column (mti);
		setup_track_separator_column (mti);
	}

	// Both views now have all their columns; give their cells the configured
	// tracker font and the same explicit height so the rows cannot drift.
	apply_cell_font ();
	sync_row_height ();
}

void
Grid::apply_cell_font ()
{
	const Pango::FontDescription font = UIConfiguration::instance ().get_TrackerFont ();

	auto apply = [&font] (Gtk::TreeView& tv) {
		std::vector<Gtk::TreeViewColumn*> cols = (std::vector<Gtk::TreeViewColumn*>)tv.get_columns ();
		for (std::vector<Gtk::TreeViewColumn*>::iterator it = cols.begin (); it != cols.end (); ++it) {
			Gtk::TreeViewColumn* col = *it;
			if (!col) {
				continue;
			}

			Gtk::CellRendererText* renderer = dynamic_cast<Gtk::CellRendererText*> (col->get_first_cell_renderer ());
			if (!renderer || renderer->property_font_desc ().get_value () == font) {
				continue;
			}

			renderer->property_font_desc () = font;

			// A font change affects both the natural row height and the
			// column width, so ask the TreeView to renegotiate them.
			gtk_tree_view_column_queue_resize (col->gobj ());
		}
	};

	apply (*this);
	apply (time_view);
}

void
Grid::sync_row_height ()
{
	if (!time_column) {
		return;
	}

	const int height = measure_row_content_height ();
	if (height <= 0) {
		return;
	}

	apply_row_height (height);
}

void
Grid::queue_row_height_sync ()
{
	if (_row_height_idle.connected ()) {
		return;
	}

	_row_height_idle = Glib::signal_idle ().connect (
		[this] () {
			sync_row_height ();
			return false;
		});
}

int
Grid::measure_row_content_height ()
{
	// All cells are given the configured tracker font (apply_cell_font), so a
	// probe using that font gives the natural row content height.
	const Pango::FontDescription font = UIConfiguration::instance ().get_TrackerFont ();

	Gtk::CellRendererText probe;
	probe.property_text () = "0";
	probe.property_font_desc () = font;

	Gdk::Rectangle cell_area;
	int x_offset = 0;
	int y_offset = 0;
	int width = 0;
	int height = 0;
	probe.get_size (*this, cell_area, x_offset, y_offset, width, height);

	return height;
}

void
Grid::apply_row_height (int height)
{
	auto apply = [height] (Gtk::TreeView& tv) {
		std::vector<Gtk::TreeViewColumn*> cols = (std::vector<Gtk::TreeViewColumn*>)tv.get_columns ();
		for (std::vector<Gtk::TreeViewColumn*>::iterator it = cols.begin (); it != cols.end (); ++it) {
			Gtk::TreeViewColumn* col = *it;
			if (!col) {
				continue;
			}

			Gtk::CellRenderer* renderer = col->get_first_cell_renderer ();
			if (!renderer || renderer->property_height ().get_value () == height) {
				continue;
			}

			renderer->property_height () = height;

			// A renderer size change is not picked up by rows that have
			// already been laid out, so flag the column (and hence its rows)
			// for size renegotiation.
			gtk_tree_view_column_queue_resize (col->gobj ());
		}
	};

	apply (*this);
	apply (time_view);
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
Grid::setup_right_padding_column (int mti)
{
	right_padding_columns[mti] = std::make_unique<TreeViewColumn> ();
	Gtk::CellRendererText* padding_renderer =
		Gtk::manage (new Gtk::CellRendererText ());
	padding_renderer->property_text () = " ";
	padding_renderer->property_xpad () = 0;
	padding_renderer->property_ypad () = 0;
	padding_renderer->property_cell_background () = background_color_str;
	right_padding_columns[mti]->pack_start (*padding_renderer, true);

	// Paint the padding like a normal tracker background cell, so it follows
	// the row background (including beat and bar shading), the current-line
	// highlight, and the undefined-region colour.
	right_padding_columns[mti]->set_cell_data_func (*padding_renderer,
		sigc::bind (sigc::mem_fun (*this, &Grid::padding_cell_data), mti));

	// Starts hidden; GridHeader::align() gives it the width needed to match
	// the track header's minimum width.
	right_padding_columns[mti]->set_min_width (0);
	right_padding_columns[mti]->set_max_width (0);
	right_padding_columns[mti]->set_visible (false);

	append_column (*right_padding_columns[mti]);
}

void
Grid::padding_cell_data (Gtk::CellRenderer* renderer, const Gtk::TreeModel::iterator& iter, int mti)
{
	Gtk::CellRendererText* text_renderer = dynamic_cast<Gtk::CellRendererText*> (renderer);
	if (!text_renderer || !iter) {
		return;
	}

	const int row_idx = to_row_index (model->get_path (iter));
	if (row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	Gtk::TreeModel::Row row = *iter;
	std::string color = row.get_value (columns->_background_color);
	if (color.empty ()) {
		color = background_color_str;
	}

	// Follow the current-line highlight. For MIDI tracks it applies only where
	// the track has a defined region; outside a region, use the undefined/base
	// colour without the current-line highlight, matching the note cells.
	// Audio tracks have no MIDI regions, so they always follow the row and
	// current-line colours.
	if (row_idx == _preview_row_idx) {
		color = preview_row_color_str;
	} else if (row_idx == current_row_idx) {
		color = step_edit () ? current_edit_row_color_str : current_row_color_str;
	}

	if (pattern.tps[mti]->is_midi_track_pattern () &&
	    !is_region_defined (row_idx, mti)) {
		color = gtk_bases_color_str;
	}

	text_renderer->property_cell_background () = color;
}

void
Grid::setup_region_name_column (int mti)
{
	std::string label ("");
	region_name_columns[mti] = std::make_unique<TreeViewColumn> (label, columns->region_name[mti]);

	append_column (*region_name_columns[mti]);

	region_name_columns[mti]->set_visible (false);
}

void
Grid::setup_note_column (int mti, int cgi)
{
	note_colnums[mti][cgi] = get_columns ().size ();
	// TODO: maybe put the information of the mti, cgi, midi_note_type or automation_type in the TreeViewColumn
	note_columns[mti][cgi] = std::make_unique<NoteColumn> (columns->note_name[mti][cgi], mti, cgi);
	CellRendererText* note_cellrenderer = dynamic_cast<CellRendererText*> (note_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attributes
	note_columns[mti][cgi]->add_attribute (note_cellrenderer->property_cell_background (), columns->_note_background_color[mti][cgi]);
	note_columns[mti][cgi]->add_attribute (note_cellrenderer->property_foreground (), columns->_note_foreground_color[mti][cgi]);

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
Grid::setup_note_channel_column (int mti, int cgi)
{
	note_channel_colnums[mti][cgi] = get_columns ().size ();
	channel_columns[mti][cgi] = std::make_unique<ChannelColumn> (columns->channel[mti][cgi], mti, cgi);
	CellRendererText* channel_cellrenderer = dynamic_cast<CellRendererText*> (channel_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attribute
	channel_columns[mti][cgi]->add_attribute (channel_cellrenderer->property_cell_background (), columns->_channel_background_color[mti][cgi]);
	channel_columns[mti][cgi]->add_attribute (channel_cellrenderer->property_foreground (), columns->_channel_foreground_color[mti][cgi]);

	// Link attributes
	channel_columns[mti][cgi]->add_attribute (channel_cellrenderer->property_attributes (), columns->_channel_attributes[mti][cgi]);

	channel_cellrenderer->property_alignment () = Pango::Alignment::ALIGN_RIGHT;
	channel_cellrenderer->property_xalign () = 1.0;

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
Grid::setup_note_velocity_column (int mti, int cgi)
{
	note_velocity_colnums[mti][cgi] = get_columns ().size ();
	velocity_columns[mti][cgi] = std::make_unique<VelocityColumn> (columns->velocity[mti][cgi], mti, cgi);
	CellRendererText* velocity_cellrenderer = dynamic_cast<CellRendererText*> (velocity_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attribute
	velocity_columns[mti][cgi]->add_attribute (velocity_cellrenderer->property_cell_background (), columns->_velocity_background_color[mti][cgi]);
	velocity_columns[mti][cgi]->add_attribute (velocity_cellrenderer->property_foreground (), columns->_velocity_foreground_color[mti][cgi]);

	// Link to attributes
	velocity_columns[mti][cgi]->add_attribute (velocity_cellrenderer->property_attributes (), columns->_velocity_attributes[mti][cgi]);

	velocity_cellrenderer->property_alignment () = Pango::Alignment::ALIGN_RIGHT;
	velocity_cellrenderer->property_xalign () = 1.0;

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
Grid::setup_note_delay_column (int mti, int cgi)
{
	note_delay_colnums[mti][cgi] = get_columns ().size ();
	delay_columns[mti][cgi] = std::make_unique<DelayColumn> (columns->delay[mti][cgi], mti, cgi);
	CellRendererText* delay_cellrenderer = dynamic_cast<CellRendererText*> (delay_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attribute
	delay_columns[mti][cgi]->add_attribute (delay_cellrenderer->property_cell_background (), columns->_delay_background_color[mti][cgi]);
	delay_columns[mti][cgi]->add_attribute (delay_cellrenderer->property_foreground (), columns->_delay_foreground_color[mti][cgi]);

	// Link attributes
	delay_columns[mti][cgi]->add_attribute (delay_cellrenderer->property_attributes (), columns->_delay_attributes[mti][cgi]);

	delay_cellrenderer->property_alignment () = Pango::Alignment::ALIGN_RIGHT;
	delay_cellrenderer->property_xalign () = 1.0;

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
Grid::setup_note_separator_column (int mti, int cgi)
{
	note_separator_colnums[mti][cgi] = get_columns ().size ();
	note_separator_columns[mti][cgi] = std::make_unique<TreeViewColumn> ("", columns->_note_empty[mti][cgi]);

	// Set width
	note_separator_columns[mti][cgi]->set_min_width (GROUP_SEPARATOR_WIDTH);
	note_separator_columns[mti][cgi]->set_max_width (GROUP_SEPARATOR_WIDTH);

	append_column (*note_separator_columns[mti][cgi]);
}

void
Grid::setup_automation_column (int mti, int cgi)
{
	automation_colnums[mti][cgi] = get_columns ().size ();
	automation_columns[mti][cgi] = std::make_unique<AutomationColumn> (columns->automation[mti][cgi], mti, cgi);
	CellRendererText* automation_cellrenderer = dynamic_cast<CellRendererText*> (automation_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attributes
	automation_columns[mti][cgi]->add_attribute (automation_cellrenderer->property_cell_background (), columns->_automation_background_color[mti][cgi]);
	automation_columns[mti][cgi]->add_attribute (automation_cellrenderer->property_foreground (), columns->_automation_foreground_color[mti][cgi]);

	// Link attributes
	automation_columns[mti][cgi]->add_attribute (automation_cellrenderer->property_attributes (), columns->_automation_attributes[mti][cgi]);

	automation_cellrenderer->property_alignment () = Pango::Alignment::ALIGN_RIGHT;
	automation_cellrenderer->property_xalign () = 1.0;
	automation_columns[mti][cgi]->set_cell_data_func (*automation_cellrenderer,
		sigc::bind (sigc::mem_fun (*this, &Grid::automation_cell_data), mti, cgi));

	// Link to editing methods
	automation_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_automation_started), mti, cgi));
	automation_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	automation_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::automation_edited));
	automation_cellrenderer->property_editable () = true;

	int column = get_columns ().size ();
	append_column (*automation_columns[mti][cgi]);
	col2auto_cgi[mti].insert (IndexBimap::value_type (column, cgi));
	available_automation_columns[mti].insert (column);
	to_col (column)->set_visible (false);
}

void
Grid::setup_automation_delay_column (int mti, int cgi)
{
	automation_delay_colnums[mti][cgi] = get_columns ().size ();
	automation_delay_columns[mti][cgi] = std::make_unique<AutomationDelayColumn> (columns->automation_delay[mti][cgi], mti, cgi);
	CellRendererText* automation_delay_cellrenderer = dynamic_cast<CellRendererText*> (automation_delay_columns[mti][cgi]->get_first_cell_renderer ());

	// Link to color attributes
	automation_delay_columns[mti][cgi]->add_attribute (automation_delay_cellrenderer->property_cell_background (), columns->_automation_delay_background_color[mti][cgi]);
	automation_delay_columns[mti][cgi]->add_attribute (automation_delay_cellrenderer->property_foreground (), columns->_automation_delay_foreground_color[mti][cgi]);

	// Link attributes
	automation_delay_columns[mti][cgi]->add_attribute (automation_delay_cellrenderer->property_attributes (), columns->_automation_delay_attributes[mti][cgi]);

	automation_delay_cellrenderer->property_alignment () = Pango::Alignment::ALIGN_RIGHT;
	automation_delay_cellrenderer->property_xalign () = 1.0;

	// Link to editing methods
	automation_delay_cellrenderer->signal_editing_started ().connect (sigc::bind (sigc::mem_fun (*this, &Grid::editing_automation_delay_started), mti, cgi));
	automation_delay_cellrenderer->signal_editing_canceled ().connect (sigc::mem_fun (*this, &Grid::editing_canceled));
	automation_delay_cellrenderer->signal_edited ().connect (sigc::mem_fun (*this, &Grid::automation_delay_edited));
	automation_delay_cellrenderer->property_editable () = true;

	int column = get_columns ().size ();
	append_column (*automation_delay_columns[mti][cgi]);
	to_col (column)->set_visible (false);
}

void
Grid::setup_automation_separator_column (int mti, int cgi)
{
	automation_separator_colnums[mti][cgi] = get_columns ().size ();
	automation_separator_columns[mti][cgi] = std::make_unique<TreeViewColumn> ("", columns->_automation_empty[mti][cgi]);

	// Set width
	automation_separator_columns[mti][cgi]->set_min_width (GROUP_SEPARATOR_WIDTH);
	automation_separator_columns[mti][cgi]->set_max_width (GROUP_SEPARATOR_WIDTH);

	append_column (*automation_separator_columns[mti][cgi]);
}

void
Grid::setup_track_separator_column (int mti)
{
	track_separator_columns[mti] = std::make_unique<TreeViewColumn> ("", columns->track_separator[mti]);

	// Set width
	track_separator_columns[mti]->set_min_width (TRACK_SEPARATOR_WIDTH);
	track_separator_columns[mti]->set_max_width (TRACK_SEPARATOR_WIDTH);

	// Only visible between tracks; redisplay_track_separator() turns it on for
	// all but the last track.
	track_separator_columns[mti]->set_visible (false);

	append_column (*track_separator_columns[mti]);
}

void
Grid::vertical_move (TreeModel::Path& path, const TreeViewColumn* col, int steps, bool wrap, bool jump)
{
	// Defensive: current_path used to be able to become empty after clicking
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

bool
Grid::step_edit() const
{
	return tracker_editor.main_toolbar.step_edit ();
}

bool
Grid::chord_mode() const
{
	return tracker_editor.main_toolbar.chord_mode ();
}

bool
Grid::wrap() const
{
	return tracker_editor.main_toolbar.wrap ();
}

bool
Grid::jump() const
{
	return tracker_editor.main_toolbar.jump ();
}

bool
Grid::stationary() const
{
	return tracker_editor.main_toolbar.stationary ();
}

bool
Grid::is_editable (int col_idx) const
{
	return is_editable (const_cast<TreeViewColumn*>(to_col (col_idx)));
}

bool
Grid::is_editable (TreeViewColumn* col) const
{
	if (col == 0)
		return false;

	CellRendererText* cellrenderer = dynamic_cast<CellRendererText*> (col->get_first_cell_renderer ());
	return cellrenderer->property_editable ();
}

bool
Grid::is_visible (int col_idx) const
{
	return is_visible (const_cast<TreeViewColumn*>(to_col (col_idx)));
}

bool
Grid::is_visible (TreeViewColumn* col) const
{
	if (col == 0)
		return false;
	return col->get_visible ();
}

bool
Grid::is_cell_defined (int row_idx, int col_idx)
{
	return is_cell_defined (to_path (row_idx), to_col (col_idx));
}

bool
Grid::is_cell_defined (int row_idx, const TreeViewColumn* col)
{
	return is_cell_defined (to_path (row_idx), col);
}

bool
Grid::is_cell_defined (const Gtk::TreeModel::Path& path, const TreeViewColumn* col)
{
	int row_idx = to_row_index (path);
	if (row_idx < 0) {
		return false;
	}
	int mti = to_mti (col);
	if (mti < 0) {
		return false;
	}

	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	if (is_note_type (col)) {
		return tc && is_region_defined (row_idx, mti);
	} else {
		int coli = to_col_index (col);
		if (tc && tc->automation_type == TrackerColumn::AutomationType::AUTOMATION_DELAY) {
			coli--;
		}
		IndexParamBimap::left_const_iterator it = col2params[mti].left.find (coli);
		return pattern.is_automation_defined (row_idx, mti, it->second);
	}
}

bool
Grid::is_region_defined (const Gtk::TreeModel::Path& path, int mti) const
{
	return is_region_defined (to_row_index (path), mti);
}

bool
Grid::is_region_defined (int row_idx, int mti) const
{
	return pattern.is_region_defined (row_idx, mti);
}

bool
Grid::is_automation_defined (int row_idx, int mti, int cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	if (id_param == TrackerUtils::defaultIDParameter ()) {
		return false;
	}

	return pattern.is_automation_defined (row_idx, mti, id_param);
}

bool
Grid::is_cell_blank (int row_idx, const Gtk::TreeViewColumn* col)
{
	return is_cell_blank (to_path (row_idx), col);
}

bool
Grid::is_cell_blank (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col)
{
	if (!is_cell_defined (path, col))
		return false;

	int mti = to_mti (col);
	int cgi = to_cgi (col);
	if (0 <= mti && 0 <= cgi) {
		if (is_note_type (col)) {
			return !has_note (path, mti, cgi);
		} else {
			int mri = to_mri (path, col);
			return !has_automation_value (to_row_index (path), mti, mri, cgi);
		}
	}
	return false;
}

int
Grid::to_mti (const TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	return tc ? tc->mti : -1;
}

int
Grid::to_cgi (const TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	if (!tc)
		return BasePattern::INVALID_CGI;
	return tc->cgi;
}

int
Grid::to_mri (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col) const
{
	int mti = to_mti (col);
	if (0 <= mti)
		return pattern.to_mri (to_row_index (path), mti);
	return -1;
}

TrackerColumn::NoteType
Grid::get_note_type (const Gtk::TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	// Separator and time columns are plain Gtk::TreeViewColumns, not
	// TrackerColumns, so the cast can fail.  SEPARATOR is the inactive
	// sentinel, making callers treat the column as neither note nor
	// automation.
	return tc ? tc->note_type : TrackerColumn::NoteType::SEPARATOR;
}

TrackerColumn::AutomationType
Grid::get_automation_type (const Gtk::TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	// Separator and time columns are plain Gtk::TreeViewColumns, not
	// TrackerColumns, so the cast can fail.  AUTOMATION_SEPARATOR is the
	// inactive sentinel for automation columns.
	return tc ? tc->automation_type : TrackerColumn::AutomationType::AUTOMATION_SEPARATOR;
}

bool
Grid::is_note_type (const Gtk::TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	return tc && tc->is_note_type ();
}

bool
Grid::is_automation_type (const Gtk::TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	return tc && tc->is_automation_type ();
}

void
Grid::select_current_track ()
{
	if (!current_tp) {
		return;
	}

	TimeAxisView* tav = tracker_editor.public_editor.time_axis_view_from_stripable (current_tp->track);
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
	if (step_edit() && current_tp && current_tp->is_midi_track_pattern ()) {
		current_tp->midi_track ()->set_step_editing (true, false);
	}
}

void
Grid::unset_step_editing_current_track ()
{
	_note_tracker.reset ();
	if (current_tp && current_tp->is_midi_track_pattern ()) {
		current_tp->midi_track ()->set_step_editing (false, false);
	}
}

void
Grid::unset_step_editing_previous_track ()
{
	_note_tracker.reset ();
	if (previous_tp && previous_tp->is_midi_track_pattern ()) {
		previous_tp->midi_track ()->set_step_editing (false, false);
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
	if (!current_tp || !current_tp->is_midi_track_pattern ()) {
		return true;
	}

	ARDOUR::MidiRingBuffer<samplepos_t>& incoming (current_tp->midi_track ()->step_edit_ring_buffer());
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
			if (current_note_type != TrackerColumn::NoteType::NOTE) {
				_note_tracker.add (pitch, ch, vel);
			}
			switch (current_note_type) {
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

	switch (current_automation_type) {
	case TrackerColumn::AutomationType::AUTOMATION_SEPARATOR:
		switch (current_note_type) {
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
		set_cursor (current_path, *to_col (current_col_idx), true);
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
	std::pair<uint8_t, uint8_t> ch_vel = set_on_note (current_row_idx, current_mti, current_mri, current_cgi, pitch);
	_note_tracker.add (pitch, ch_vel.first, ch_vel.second);

	// In chord mode, move the cursor to the right to form a chord and differ
	// vertical move once the notes have been released.
	if (chord_mode()) {
		horizontal_move_current_cursor (1, true);
	} else {
		vertical_move_current_cursor_default_steps (wrap(), jump());
	}

	if (play) {
		play_note (current_mti, pitch, ch_vel.first, ch_vel.second);
	}
	return true;
}

bool
Grid::step_editing_set_on_note (uint8_t pitch, uint8_t ch, uint8_t vel, bool play)
{
	std::pair<uint8_t, uint8_t> ch_vel = set_on_note (current_row_idx, current_mti, current_mri, current_cgi, pitch, ch, vel);
	_note_tracker.add (pitch, ch_vel.first, ch_vel.second);

	// In chord mode, move the cursor to the right to form a chord and differ
	// vertical move once the notes have been released.
	if (chord_mode()) {
		horizontal_move_current_cursor (1, true);
	} else {
		vertical_move_current_cursor_default_steps (wrap(), jump());
	}

	if (play)
		play_note (current_mti, pitch, ch_vel.first, ch_vel.second);
	return true;
}

bool
Grid::step_editing_set_off_note ()
{
	set_off_note (current_row_idx, current_mti, current_mri, current_cgi);
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_delete_note ()
{
	delete_note (current_row_idx, current_mti, current_mri, current_cgi);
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
		set_cursor (current_path, *to_col (current_col_idx), true);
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
	NotePtr note = get_on_note (current_row_idx, current_mti, current_cgi);
	if (note) {
		int ch = note->channel ();
		int new_ch = TrackerUtils::change_digit (ch + (is_hex () ? 0 : 1), digit, current_pos, base (), precision ());
		set_note_channel (current_mti, current_mri, note, new_ch - (is_hex () ? 0 : 1));
	}
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_set_note_channel (uint8_t ch)
{
	NotePtr note = get_on_note (current_row_idx, current_mti, current_cgi);
	if (note) {
		set_note_channel (current_mti, current_mri, note, ch);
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
	NotePtr note = get_on_note (current_row_idx, current_mti, current_cgi);
	if (note) {
		int vel = note->velocity ();
		int new_vel = TrackerUtils::change_digit (vel, digit, current_pos, base (), precision ());
		set_note_velocity (current_mti, current_mri, note, new_vel);
	}
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_set_note_velocity (uint8_t vel)
{
	NotePtr note = get_on_note (current_row_idx, current_mti, current_cgi);
	if (note) {
		set_note_velocity (current_mti, current_mri, note, vel);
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
	NotePtr on_note = get_on_note (current_row_idx, current_mti, current_cgi);
	NotePtr off_note = get_off_note (current_row_idx, current_mti, current_cgi);
	if (on_note || off_note) {
		// Fetch delay
		int old_delay = on_note ? get_on_note_delay (on_note, current_row_idx, current_mti, current_mri)
			: get_off_note_delay (off_note, current_row_idx, current_mti, current_mri);

		// Update delay
		int new_delay = TrackerUtils::change_digit_or_sign (old_delay, digit, current_pos, base (), precision ());
		set_note_delay (current_row_idx, current_mti, current_mri, current_cgi, new_delay);
	}

	// Move the cursor
	vertical_move_current_cursor_default_steps (wrap(), jump());
	return true;
}

bool
Grid::step_editing_delete_note_delay ()
{
	NotePtr note = get_note (current_row_idx, current_mti, current_cgi);
	if (note) {
		set_note_delay (current_row_idx, current_mti, current_mri, current_cgi, 0);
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
	std::pair<double, bool> val_def = get_automation_value (current_row_idx, current_mti, current_mri, current_cgi);
	double oval = val_def.second ? val_def.first : get_automation_interpolation_value (current_row_idx, current_mti, current_mri, current_cgi);

	// Set new value
	// Round in case it is int automation
	if (is_int_param (current_mti, current_mri, get_id_param (current_mti, current_cgi))) {
		oval = std::round (oval);
	}

	double nval = TrackerUtils::change_digit_or_sign (oval, digit, current_pos, base (), precision ());

	// TODO: replace by lock, and have redisplay_grid_connect_call immediately
	// return when such lock is taken.
	redisplay_grid_connect_call_enabled = false;
	set_automation_value (current_row_idx, current_mti, current_mri, current_cgi, nval);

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
	delete_automation_value (current_row_idx, current_mti, current_mri, current_cgi);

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
	std::pair<int, bool> val_def = get_automation_delay (current_row_idx, current_mti, current_mri, current_cgi);
	int old_delay = val_def.first;

	// For some unknown reason, changing the delay does not trigger a
	// redisplay_grid_connect_call. For that reason we directly call it. But
	// before that we have to disable connect calls.
	redisplay_grid_connect_call_enabled = false;

	// Set new value
	if (val_def.second) {
		int new_delay = TrackerUtils::change_digit_or_sign (old_delay, digit, current_pos, base (), precision ());
		set_automation_delay (current_row_idx, current_mti, current_mri, current_cgi, new_delay);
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
	delete_automation_delay (current_row_idx, current_mti, current_mri, current_cgi);

	// Move cursor
	vertical_move_current_cursor_default_steps (wrap(), jump());

	// TODO: this highly inefficient, optimize
	redisplay_grid_direct_call ();
	set_underline_current_step_edit_cell ();
	redisplay_grid_connect_call_enabled = true;

	return true;
}

void
Grid::vertical_move_current_cursor (int steps, bool wrap, bool jump, bool set_playhead)
{
	TreeModel::Path path = current_path;
	TreeViewColumn* col = to_col (current_col_idx);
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
	TreeModel::Path path = current_path;
	vertical_move (path, 0, steps, wrap, jump);
	set_current_row (path, set_playhead);
}

void
Grid::horizontal_move_current_cursor (int steps, bool group, bool track)
{
	int colnum = current_col_idx;
	TreeModel::Path path = current_path;
	horizontal_move (colnum, current_path, steps, group, track);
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
		if (is_cell_defined (current_path, current_col))
			set_current_col (current_col);
	}

	return ret;
}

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
		set_cursor (current_path, *to_col (current_col_idx), true);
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
				play_note (current_mti, pitch);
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
Grid::step_editing_key_release (GdkEventKey* ev)
{
	// Make sure there is a current track
	if (!current_tp) {
		return false;
	}

	// Make sure it is a midi track
	if (!current_tp->is_midi_track_pattern ()) {
		return false;
	}

	// Release a possible on note and move cursor if in chord mode
	uint8_t pitch = pitch_key (ev);
	if (pitch < 128) {
		release_note (current_mti, pitch);
		if (current_note_type == TrackerColumn::NoteType::NOTE && chord_mode() && _note_tracker.empty()) {
			vertical_move_current_cursor_default_steps (wrap(), jump());
		}

		return true;
	}

	return false;
}

bool
Grid::non_editing_key_release (GdkEventKey* ev)
{
	// Make sure there is a current track
	if (!current_tp) {
		return false;
	}

	// Make sure it is a midi track
	if (!current_tp->is_midi_track_pattern ()) {
		return false;
	}

	// Release a possible on note
	uint8_t pitch = pitch_key (ev);
	if (pitch < 128) {
		release_note (current_mti, pitch);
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
				if (is_cell_defined (path, current_col)) {
					set_current_cursor (path, current_col, true);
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
				// current_col/current_col_idx untouched, so the horizontal
				// cursor position is preserved.
				set_current_row (path, true);

				// set_current_row() only redraws the row background; the
				// cursor cell background and its step-edit underline are
				// drawn by set_current_col().  Repaint them if the cell at
				// the unchanged column is valid on the new row.
				if (is_current_col_defined () && is_cell_defined (path, current_col)) {
					set_current_col (current_col);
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
