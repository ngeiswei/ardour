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
}



void
Grid::redisplay_global_columns ()
{
	// If no global changes, then skip
	if (!_phenomenal_diff.full) {
		return;
	}

	// Set Time column, row background color, font
	TreeModel::Children::iterator row_it = model->children ().begin ();
	for (RowIdx row_idx = 0; row_idx < pattern.global_nrows; row_idx++) {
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
		Gdk::Color row_background_color = (is_row_beat ? (is_row_bar ?
		                                     bar_background_color
		                                     : beat_background_color)
		                                    : background_color);
		// Give every color column of the fresh row a sane default, so that
		// a cell whose color no redisplay pass happens to write still
		// renders with the row defaults rather than with uninitialized
		// colors (the color attributes are always applied).
		columns->init_colors (row, row_background_color, passive_foreground_color);
		set_cell (row, columns->_background_color, row_background_color);

		set_cell (row, columns->_time_background_color, row_background_color);	}
}

void
Grid::redisplay_grid ()
{
	if (editing.editable) {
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
	tracker_editor.main_toolbar.delay_spinner.get_adjustment ()->set_lower (pattern.tps.front ()->delay_ticks_min ());
	tracker_editor.main_toolbar.delay_spinner.get_adjustment ()->set_upper (pattern.tps.front ()->delay_ticks_max ());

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
	// cursor.row, leaving it dangling while cursor.row_idx still looks
	// valid.  Invalidate the index and drop the stale row so the guards in
	// redisplay_row_background(), unset_underline_current_step_edit_cell(),
	// etc. do not dereference it before set_current_row() installs a fresh
	// row.
	if (cursor.row_idx >= pattern.global_nrows) {
		cursor.row_idx = BasePattern::INVALID_ROW;
		cursor.row = Gtk::TreeModel::Row ();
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

	redisplay_left_right_separator_columns ();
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

void
Grid::redisplay_undefined_notes (TreeModel::Row& row, MtiIdx mti)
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
Grid::redisplay_undefined_note (TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	// cgi stands from column group index
	set_cell (row, columns->note_name[mti][cgi], "");
	set_cell (row, columns->channel[mti][cgi], "");
	set_cell (row, columns->velocity[mti][cgi], "");
	set_cell (row, columns->delay[mti][cgi], "");

	// TODO: replace gtk_bases_color by a custom one
	const Gdk::Color& bases_color = gtk_bases_color;
	set_cell (row, columns->_note_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_channel_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_velocity_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_delay_background_color[mti][cgi], bases_color);
}

void
Grid::redisplay_undefined_automations (TreeModel::Row& row, MtiIdx mti, const ParameterSet& enabled_params)
{
	for (const Evoral::Parameter& param : enabled_params)
	{
		CgiIdx cgi = to_cgi (mti, PBD::ID (0), param);
		if (cgi < 0 || (size_t)cgi >= automation_colnums[mti].size ()) {
			continue;
		}
		redisplay_undefined_automation (row, mti, cgi);
	}
}

void
Grid::redisplay_track_separator (MtiIdx mti)
{
	track_separator_columns[mti]->set_visible (pattern.tps[mti]->enabled);
}

void
Grid::redisplay_track_separator_columns ()
{
	for (size_t mti = 0; mti < pattern.tps.size () && mti < track_separator_columns.size (); mti++) {
		redisplay_track_separator (mti);
	}
}

void
Grid::redisplay_left_right_separator_columns ()
{
	if (!model) {
		return;
	}

	// If the number of rows changed, every row must (re)get its separator
	// color.  Otherwise only the tracks whose color changed need updating.
	const bool force = pattern.global_nrows != _left_right_separator_nrows;
	for (size_t mti = 0; mti < pattern.tps.size () && mti < left_separator_columns.size (); mti++) {
		redisplay_left_right_separator_columns (mti, force);
	}
	_left_right_separator_nrows = pattern.global_nrows;
}

void
Grid::redisplay_left_right_separator_columns (MtiIdx mti, bool force)
{
	if (!model) {
		return;
	}
	if (mti < 0 || mti >= (int)pattern.tps.size () || mti >= (int)left_separator_columns.size ()) {
		return;
	}

	// A track pattern from a previous session (or a previously selected track)
	// may still be present but disabled.  Do not try to look up its time axis
	// view in the current editor: it does not exist there.
	if (!pattern.tps[mti]->enabled || !pattern.tps[mti]->track) {
		return;
	}

	// Display track color for background.  The color is the same for every row
	// of the track, so compute it once and remember it, so that an unchanged
	// track can skip the whole row loop.
	TimeAxisView* tav =
		tracker_editor.public_editor.time_axis_view_from_stripable (pattern.tps[mti]->track);
	if (!tav) {
		return;
	}
	const Gdk::Color color = tav->color ();
	if (!force && mti < (int)_left_right_separator_color.size () && _left_right_separator_color[mti] == color) {
		return;
	}
	if ((int)_left_right_separator_color.size () <= mti) {
		_left_right_separator_color.resize (pattern.tps.size ());
	}
	_left_right_separator_color[mti] = color;

	// NOTE: the separator *width* is no longer adjusted here.  It is done
	// separately by GridHeader::align(), which runs deferred (after the
	// TreeView has been laid out) so that it uses the natural widths of the
	// filled columns rather than the transient 0-width state right after
	// a schema rebuild.
	TreeModel::Children::iterator row_it = model->children ().begin ();
	const int nrows = std::min (pattern.global_nrows, (int)model->children ().size ());
	for (RowIdx row_idx = 0; row_idx < nrows; row_idx++, ++row_it) {
		Gtk::TreeModel::Row row = *row_it;
		set_cell (row, columns->_left_right_separator_background_color[mti], color);
	}
}

void
Grid::redisplay_left_right_separator_columns (TrackPtr track)
{
	for (size_t mti = 0; mti < pattern.tps.size (); ++mti) {
		if (pattern.tps[mti]->track == track) {
			redisplay_left_right_separator_columns (mti, true);
			// Refresh the region boundary overlay, whose colour follows the
			// track colour.
			queue_draw ();
			return;
		}
	}
}

std::set<RowIdx>
Grid::region_boundary_rows (MtiIdx mti) const
{
	std::set<RowIdx> rows;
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
Grid::on_grid_expose (GdkEventExpose* ev)
{
	// Only overlay the scrolling content window; expose events for the tree
	// view's frame window must be left untouched.
	if (!model || pattern.global_nrows == 0 ||
	    left_separator_columns.size () < pattern.tps.size ()) {
		return false;
	}
	Glib::RefPtr<Gdk::Window> bin_window = get_bin_window ();
	if (!bin_window || ev->window != bin_window->gobj ()) {
		return false;
	}

	// get_background_area () is only non-deprecated in its const version.
	const Gtk::TreeView* tv = this;

	// Do not query rows that the model does not hold (yet).
	const int nrows = std::min (pattern.global_nrows, (int)model->children ().size ());
	if (nrows <= 0) {
		return false;
	}

	Cairo::RefPtr<Cairo::Context> cr = bin_window->create_cairo_context ();
	cr->save ();
	cr->rectangle (ev->area.x, ev->area.y, ev->area.width, ev->area.height);
	cr->clip ();

	// The x extent of a track does not depend on the row, and there is no
	// horizontal scrolling, so it is enough to query it once, using the first
	// row.
	const Gtk::TreeModel::Path first_path = to_path (RowIdx (0));

	for (size_t mti = 0; mti < pattern.tps.size () && mti < left_separator_columns.size (); mti++) {
		const std::set<RowIdx> rows = region_boundary_rows (mti);
		if (rows.empty ()) {
			continue;
		}

		// Track colour, matching the left/right separator columns.
		auto* tav = tracker_editor.public_editor.time_axis_view_from_stripable (pattern.tps[mti]->track);
		if (!tav) {
			continue;
		}
		const Gdk::Color color = tav->color ();

		// Horizontal extent of the track.
		Gdk::Rectangle left_rect;
		tv->get_background_area (first_path, *left_separator_columns[mti], left_rect);
		const double x = left_rect.get_x ();
		const double w = get_track_width (mti);

		cr->set_source_rgba (color.get_red_p (), color.get_green_p (), color.get_blue_p (), 1.0);
		std::vector<double> dashes;
		dashes.push_back (6.0);
		dashes.push_back (6.0);
		cr->set_dash (dashes, 0.0);
		cr->set_line_width (2.0);

		for (std::set<RowIdx>::const_iterator it = rows.begin (); it != rows.end (); ++it) {
			const RowIdx row = *it;
			Gdk::Rectangle r;
			double y;
			if (row < nrows) {
				// Boundary between two rows: draw on the top edge of the row.
				tv->get_background_area (to_path (row), *left_separator_columns[mti], r);
				y = r.get_y () + 0.5;
			} else if (row == nrows) {
				// A region ending exactly at the bottom of the grid: draw on the
				// bottom edge of the last row.
				tv->get_background_area (to_path (nrows - 1), *left_separator_columns[mti], r);
				y = r.get_y () + r.get_height () - 0.5;
			} else {
				continue;
			}
			cr->move_to (x, y);
			cr->line_to (x + w, y);
		}
		cr->stroke ();
	}

	cr->restore ();

	return false; // let the event propagate
}

void
Grid::redisplay_undefined_automation (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	// Set empty forground
	set_cell (row, columns->automation[mti][cgi], "");
	set_cell (row, columns->automation_delay[mti][cgi], "");

	// Set undefined background color
	const Gdk::Color& bases_color = gtk_bases_color;
	set_cell (row, columns->_automation_background_color[mti][cgi], bases_color);
	set_cell (row, columns->_automation_delay_background_color[mti][cgi], bases_color);
}

void
Grid::redisplay_note_background (TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	if (!is_valid_note_column (mti, cgi)) {
		return;
	}

	Gdk::Color row_background_color = row[columns->_background_color];
	set_cell (row, columns->_note_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_channel_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_velocity_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_delay_background_color[mti][cgi], row_background_color);
}

void
Grid::redisplay_current_row_background ()
{
	if (cursor.row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	/* The row being auditioned overrides the current row colour, so the
	 * feedback survives the cursor moving back onto it.
	 */
	const Gdk::Color& color = (cursor.row_idx == _preview_row_idx) ?
		preview_row_color :
		(step_edit() ? current_edit_row_color : current_row_color);

	redisplay_row_background_color (cursor.row, cursor.row_idx, color);
}

void
Grid::redisplay_current_note_cursor (TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	if (!is_valid_note_column (mti, cgi)) {
		return;
	}

	const Gdk::Color& color = cursor_color;

	switch (cursor.note_type) {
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
Grid::redisplay_blank_note_foreground (TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	// Fill with blank
	set_cell (row, columns->note_name[mti][cgi], mk_note_blank ());
	set_cell (row, columns->channel[mti][cgi], mk_ch_blank ());
	set_cell (row, columns->velocity[mti][cgi], mk_vel_blank ());
	set_cell (row, columns->delay[mti][cgi], mk_delay_blank ());

	// Grey out infoless cells
	const Gdk::Color& passive_color = passive_foreground_color;
	set_cell (row, columns->_note_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_channel_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_velocity_foreground_color[mti][cgi], passive_color);
	set_cell (row, columns->_delay_foreground_color[mti][cgi], passive_color);
}

void
Grid::redisplay_automation_background (TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	if (!is_valid_automation_column (mti, cgi)) {
		return;
	}

	Gdk::Color row_background_color = row[columns->_background_color];
	set_cell (row, columns->_automation_background_color[mti][cgi], row_background_color);
	set_cell (row, columns->_automation_delay_background_color[mti][cgi], row_background_color);
}

void
Grid::redisplay_note_foreground (TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi)
{
	if (is_note_displayable (row_idx, mti, mri, cgi)) {
		const Gdk::Color& active_color = active_foreground_color;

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
		          active_foreground_color);
	}
}

void
Grid::redisplay_current_automation_cursor (TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	if (!is_valid_automation_column (mti, cgi)) {
		return;
	}

	const Gdk::Color& color = cursor_color;

	switch (cursor.automation_type) {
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
	if (cursor.row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	if (cursor.is_note_type) {
		redisplay_current_note_cursor (cursor.row, cursor.mti, cursor.cgi);
	} else {
		redisplay_current_automation_cursor (cursor.row, cursor.mti, cursor.cgi);
	}
}

void
Grid::redisplay_blank_automation_foreground (TreeModel::Row& row, MtiIdx mti, CgiIdx cgi)
{
	// Fill with blank
	set_cell (row, columns->automation[mti][cgi], mk_automation_blank ());
	set_cell (row, columns->automation_delay[mti][cgi], mk_delay_blank ());

	// Fill default foreground color
	set_cell (row, columns->_automation_delay_foreground_color[mti][cgi],
	          passive_foreground_color);
}

void
Grid::redisplay_automation (TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const IDParameter& id_param)
{
	if (is_automation_displayable (row_idx, mti, mri, id_param)) {
		double val = pattern.get_automation_value (row_idx, mti, mri, id_param).first;
		set_cell (row, columns->automation[mti][cgi], TrackerUtils::num_to_string (val, base (), precision ()));
		int delay = pattern.get_automation_delay (row_idx, mti, mri, id_param).first;
		if (delay != 0) {
			set_cell (row, columns->automation_delay[mti][cgi], TrackerUtils::num_to_string (delay, base (), precision ()));
			set_cell (row, columns->_automation_delay_foreground_color[mti][cgi],
			          active_foreground_color);
		}
	} else {
		set_cell (row, columns->automation[mti][cgi], undisplayable_str);
	}
	set_cell (row, columns->_automation_foreground_color[mti][cgi],
	          active_foreground_color);
}

void
Grid::redisplay_automation_interpolation (TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const IDParameter& id_param)
{
	double inter_val = get_automation_interpolation_value (row_idx, mti, mri, id_param);
	if (is_int_param (mti, mri, id_param)) {
		set_cell (row, columns->automation[mti][cgi], TrackerUtils::num_to_string ((int)std::round (inter_val), base (), precision ()));
	} else {
		set_cell (row, columns->automation[mti][cgi], TrackerUtils::num_to_string (inter_val, base (), precision ()));
	}
	set_cell (row, columns->_automation_foreground_color[mti][cgi],
	          passive_foreground_color);
}

void
Grid::redisplay_cell_background (RowIdx row_idx, ColIdx col_idx)
{
	Gtk::TreeViewColumn* col = to_col (col_idx);
	if (!col) {
		return;
	}

	MtiIdx mti = to_mti (col);
	CgiIdx cgi = to_cgi (col);
	if (mti < 0 || cgi < 0) {
		// Separator / region name / any non-data column.
		return;
	}

	if (row_idx < 0 || pattern.global_nrows <= row_idx) {
		return;
	}

	Gtk::TreeModel::Row row = to_row (row_idx);
	if (is_note_type (col)) {
		redisplay_note_background (row, mti, cgi);
	} else if (is_automation_type (col)) {
		redisplay_automation_background (row, mti, cgi);
	}
}

void
Grid::redisplay_row_background (Gtk::TreeModel::Row& row, RowIdx row_idx)
{
	if (row_idx == BasePattern::INVALID_ROW) {
		return;
	}

	/* The row being auditioned keeps its preview colour until the audition is
	 * over, even when it is repainted in the meantime (moving the cursor,
	 * following the playhead, ...).
	 */
	if (row_idx == _preview_row_idx) {
		redisplay_row_background_color (row, row_idx, preview_row_color);
	} else {
		redisplay_row_background_color (row, row_idx, row[columns->_background_color]);
	}
}

void
Grid::redisplay_row_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, const Gdk::Color& color)
{
	set_cell (row, columns->_time_background_color, color);
	for (size_t mti = 0; mti < pattern.tps.size (); mti++) {
		redisplay_row_mti_background_color (row, row_idx, mti, color);
	}
}

void
Grid::redisplay_row_mti_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, const Gdk::Color& color)
{
	if (is_region_defined (row_idx, mti)) {
		// Set current row background color for notes
		redisplay_row_mti_notes_background_color (row, row_idx, mti, color);
	}

	// Set current row background colors for MIDI and track automations
	MriIdx mri = pattern.to_mri (row_idx, mti);
	IDParameterSet id_params = pattern.get_enabled_parameters (mti, mri);
	redisplay_row_mti_automations_background_color (row, row_idx, mti, id_params, color);
}

void
Grid::redisplay_row_mti_notes_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, const Gdk::Color& color)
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
Grid::redisplay_row_mti_automations_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, const IDParameterSet& id_params, const Gdk::Color& color)
{
	for (const IDParameter& id_param : id_params) {
		CgiIdx cgi = to_cgi (mti, id_param);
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
	int current_row_idx_from_beats = pattern.row_at_beats (cursor.beats);
	if (is_current_cursor_defined ()) {
		set_current_cursor (current_row_idx_from_beats, cursor.column, false, false);
	} else {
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
Grid::redisplay_track (MtiIdx mti, const TrackPatternPhenomenalDiff* tp_diff)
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
Grid::redisplay_midi_track (MtiIdx mti, const MidiTrackPattern& mtp, const MidiTrackPatternPhenomenalDiff* mtp_diff)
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
Grid::redisplay_track_all_automations (MtiIdx mti, const TrackAllAutomationsPattern& taap, const TrackAllAutomationsPatternPhenomenalDiff* taap_diff)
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
Grid::redisplay_main_automations (MtiIdx mti, const MainAutomationPattern& map, const AutomationPatternPhenomenalDiff* map_diff)
{
	redisplay_track_automations (mti, PBD::ID (0), map, map_diff);
}

void
Grid::redisplay_processor_automations (MtiIdx mti, const ProcessorAutomationPattern& pap, const AutomationPatternPhenomenalDiff* pap_diff)
{
	redisplay_track_automations (mti, pap.id (), pap, pap_diff);
}

void
Grid::redisplay_track_automations (MtiIdx mti, const PBD::ID& id, const TrackAutomationPattern& tap, const AutomationPatternPhenomenalDiff* tap_diff)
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
Grid::redisplay_track_automation_param (MtiIdx mti, const TrackAutomationPattern& tap, const IDParameter& id_param, const RowsPhenomenalDiff* rows_diff)
{
	CgiIdx cgi = to_cgi (mti, id_param);
	if (cgi < 0 || (size_t)cgi >= automation_colnums[mti].size ()) {
		return;
	}

	if (rows_diff == 0 || rows_diff->full) {
		for (RowIdx row_idx = 0; row_idx < tap.nrows; row_idx++) {
			redisplay_track_automation_param_row (mti, cgi, row_idx, tap, id_param);
		}
	} else {
		for (std::set<RowIdx>::const_iterator it = rows_diff->rows.begin (); it != rows_diff->rows.end (); ++it) {
			redisplay_track_automation_param_row (mti, cgi, *it, tap, id_param);
		}
	}
}

void
Grid::redisplay_track_automation_param_row (MtiIdx mti, CgiIdx cgi, RowIdx row_idx, const TrackAutomationPattern& tap, const IDParameter& id_param)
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

	MriIdx mri = -1;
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
Grid::redisplay_inter_midi_regions (MtiIdx mti)
{
	// The set of region automation parameters is the same for every undefined
	// row, and computing it walks the whole parameter map and allocates a set,
	// so compute it once per track rather than once per row.
	ParameterSet enabled_params;
	if (pattern.tps[mti]->is_midi_track_pattern () &&
	    !pattern.tps[mti]->midi_track_pattern ()->mrps.empty ()) {
		// Consider the first region: the parameters should be the same in all
		// other regions.
		enabled_params = pattern.midi_region_pattern (mti, 0).mrap.get_enabled_parameters ();
	}

	TreeModel::Children::iterator row_it = model->children ().begin ();
	const int nrows = std::min (pattern.global_nrows, (int)model->children ().size ());
	for (RowIdx row_idx = 0; row_idx < nrows; row_idx++, ++row_it) {
		// Get row
		TreeModel::Row row = *row_it;
		if (!is_region_defined (row_idx, mti)) {
			redisplay_undefined_notes (row, mti);
			redisplay_undefined_automations (row, mti, enabled_params);
		}
	}
}

void
Grid::redisplay_midi_region (MtiIdx mti, MriIdx mri, const MidiRegionPattern& mrp, const MidiRegionPatternPhenomenalDiff* mrp_diff)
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
Grid::redisplay_region_notes (MtiIdx mti, MriIdx mri, const MidiNotesPattern& mnp, const MidiNotesPatternPhenomenalDiff* mnp_diff)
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
Grid::redisplay_region_automations (MtiIdx mti, MriIdx mri, const MidiRegionAutomationPattern& mrap, const MidiRegionAutomationPatternPhenomenalDiff* mrap_diff)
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
Grid::redisplay_region_automation_param (MtiIdx mti, MriIdx mri, const MidiRegionAutomationPattern& mrap, const Evoral::Parameter& param, const RowsPhenomenalDiff* rows_diff)
{
	CgiIdx cgi = to_cgi (mti, PBD::ID (0), param);
	if (cgi < 0 || (size_t)cgi >= automation_colnums[mti].size ()) {
		return;
	}

	int row_offset = get_row_offset (mti, mri);
	if (rows_diff == 0 || rows_diff->full) {
		for (RowIdx row_idx = 0; row_idx < mrap.nrows; row_idx++) {
			redisplay_region_automation_param_row (mti, mri, cgi, row_idx + row_offset, mrap, param);
		}
	} else {
		for (std::set<RowIdx>::const_iterator it = rows_diff->rows.begin (); it != rows_diff->rows.end (); ++it) {
			redisplay_region_automation_param_row (mti, mri, cgi, *it + row_offset, mrap, param);
		}
	}
}

void
Grid::redisplay_region_automation_param_row (MtiIdx mti, MriIdx mri, CgiIdx cgi, RowIdx row_idx, const MidiRegionAutomationPattern& mrap, const Evoral::Parameter& param)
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
Grid::redisplay_note_column (MtiIdx mti, MriIdx mri, CgiIdx cgi, const MidiNotesPattern& mnp, const RowsPhenomenalDiff* rows_diff)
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
		for (std::set<RowIdx>::const_iterator row_it = rows_diff->rows.begin (); row_it != rows_diff->rows.end (); ++row_it) {
			redisplay_note (mti, mri, cgi, row_offset + *row_it, mnp);
		}
	}
}

void
Grid::redisplay_note (MtiIdx mti, MriIdx mri, CgiIdx cgi, RowIdx row_idx, const MidiNotesPattern& mnp)
{
	Gtk::TreeModel::Row row = to_row (row_idx);
	redisplay_note_row (row, mti, mri, cgi, row_idx, mnp);
}

void
Grid::redisplay_note_row (Gtk::TreeModel::Row& row, MtiIdx mti, MriIdx mri, CgiIdx cgi, RowIdx row_idx, const MidiNotesPattern& mnp)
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
Grid::note_cell_data (Gtk::CellRenderer* renderer, const Gtk::TreeModel::iterator& iter, MtiIdx mti, CgiIdx cgi, TrackerColumn::NoteType type)
{
	CellRendererText* text_renderer = dynamic_cast<CellRendererText*> (renderer);
	if (!text_renderer) {
		return;
	}

	const Gtk::TreeModelColumn<std::string>* text_col = 0;
	const Gtk::TreeModelColumn<Gdk::Color>* background_col = 0;
	const std::string* blank = 0;

	switch (type) {
	case TrackerColumn::NoteType::NOTE:
		text_col = &columns->note_name[mti][cgi];
		background_col = &columns->_note_background_color[mti][cgi];
		blank = &mk_note_blank ();
		break;
	case TrackerColumn::NoteType::CHANNEL:
		text_col = &columns->channel[mti][cgi];
		background_col = &columns->_channel_background_color[mti][cgi];
		blank = &mk_ch_blank ();
		break;
	case TrackerColumn::NoteType::VELOCITY:
		text_col = &columns->velocity[mti][cgi];
		background_col = &columns->_velocity_background_color[mti][cgi];
		blank = &mk_vel_blank ();
		break;
	case TrackerColumn::NoteType::DELAY:
		text_col = &columns->delay[mti][cgi];
		background_col = &columns->_delay_background_color[mti][cgi];
		blank = &mk_delay_blank ();
		break;
	default:
		return;
	}

	Gtk::TreeModel::Row row = *iter;
	std::string text = row[*text_col];
	Gdk::Color background = row[*background_col];

	// Undefined cells (outside any region) intentionally have no content.  They
	// are marked with the gtk_bases background colour by
	// redisplay_undefined_note().  Do not turn them into blank placeholders.
	if (text.empty () && background == gtk_bases_color) {
		return;
	}

	if (text.empty ()) {
		text_renderer->property_text () = *blank;
	}

	// Background and foreground colors come straight from the model columns
	// (bound via the *-gdk attributes); every row's color columns are
	// initialized at creation time (see init_colors) and repainted by the
	// redisplay passes, so no fallback is needed here.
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
		RowIdx top_row_idx = std::max (int (_subgrid_selector.prev_top_row_idx), 0);
		RowIdx bottom_row_idx = std::min (int (_subgrid_selector.prev_bottom_row_idx), max_row_idx);
		ColIdx left_col_idx = std::max (int (_subgrid_selector.prev_left_col_idx), 0);
		ColIdx right_col_idx = std::min (int (_subgrid_selector.prev_right_col_idx), max_col_idx);
		// Undisplay selection
		for (RowIdx row_idx = top_row_idx; row_idx <= bottom_row_idx; row_idx++) {
			for (ColIdx col_idx = left_col_idx; col_idx <= right_col_idx; col_idx++) {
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
			RowIdx top_row_idx = std::max (int (_subgrid_selector.top_row_idx), 0);
			RowIdx bottom_row_idx = std::min (int (_subgrid_selector.bottom_row_idx), max_row_idx);
			ColIdx left_col_idx = std::max (int (_subgrid_selector.left_col_idx), 0);
			ColIdx right_col_idx = std::min (int (_subgrid_selector.right_col_idx), max_col_idx);
			// Display selection
			for (RowIdx row_idx = top_row_idx; row_idx <= bottom_row_idx; row_idx++) {
				for (ColIdx col_idx = left_col_idx; col_idx <= right_col_idx; col_idx++) {
					redisplay_cell_selection (row_idx, col_idx);
				}
			}
		}
	}
}

void
Grid::redisplay_cell_selection (RowIdx row_idx, ColIdx col_idx)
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
Grid::redisplay_note_cell_selection (RowIdx row_idx, const Gtk::TreeViewColumn* col)
{
	// TODO: can be refactored with Grid::redisplay_current_note_cursor
	MtiIdx mti = to_mti (col);
	CgiIdx cgi = to_cgi (col);
	Gtk::TreeModel::Row row = to_row (row_idx);
	const Gdk::Color& sel_color = selection_color;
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
Grid::redisplay_automation_cell_selection (RowIdx row_idx, const Gtk::TreeViewColumn* col)
{
	// TODO: can be refactored with Grid::redisplay_current_automation_cursor
	MtiIdx mti = to_mti (col);
	CgiIdx cgi = to_cgi (col);
	Gtk::TreeModel::Row row = to_row (row_idx);
	const Gdk::Color& sel_color = selection_color;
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
Grid::redisplay_audio_track (MtiIdx mti, const AudioTrackPattern& atp, const AudioTrackPatternPhenomenalDiff* atp_diff)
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
