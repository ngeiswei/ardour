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

const std::string Grid::note_off_str = "===";

const std::string Grid::undisplayable_str = "***";

Grid::Grid (TrackerEditor& te)
	: tracker_editor (te)
	, capacity_tracks (0)
	, pattern (te, te.build_regions_per_track (), true /* connect */)
	, prev_pattern (te, te.build_regions_per_track (), false /* not connect */)
	, clock_pos (0)
	, last_keyval (GDK_VoidSymbol)
	, redisplay_grid_connect_call_enabled (true)
	, time_column (nullptr)
	, _last_base (-1)
	, _force_full_redisplay (false)
	, _fresh_rows (false)
	, _left_right_separator_nrows (-1)
	, _preview_row_idx (BasePattern::INVALID_ROW)
	, _subgrid_selector (te)
{
	UIConfiguration::instance().ParameterChanged.connect (sigc::mem_fun (*this, &Grid::parameter_changed));
	UIConfiguration::instance().ColorsChanged.connect (sigc::mem_fun (*this, &Grid::color_changed));
	read_keyboard_layout ();
	read_colors ();

	// Overlay the region boundary lines on top of the rendered cells.  The
	// default of Gtk::Widget::signal_expose_event().connect() is to invoke the
	// handler after the default handler (i.e. after the tree view has drawn its
	// cells), which is exactly what we need.
	signal_expose_event ().connect (sigc::mem_fun (*this, &Grid::on_grid_expose));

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

void
Grid::redisplay_visible_left_separator (MtiIdx mti) const
{
	left_separator_columns[mti]->set_visible (pattern.tps[mti]->enabled);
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
			CgiIdx cgi = cac_it->second;
			ColIdx col = automation_colnum (mti, cgi);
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
			CgiIdx cgi = cac_it->second;
			ColIdx col = automation_delay_colnum (mti, cgi);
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
			ColIdx col = automation_separator_colnum (mti, cgi);
			bool visible = pattern.tps[mti]->enabled && TrackerUtils::is_in (automation_colnums[mti][cgi], visible_automation_columns);
			if (visible) {
				greatest_visible_col = std::max (greatest_visible_col, int (col));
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

void
Grid::redisplay_visible_right_separator (MtiIdx mti) const
{
	right_separator_columns[mti]->set_visible (pattern.tps[mti]->enabled);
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
Grid::read_keyboard_layout ()
{
	PianoKeyBindings::Layout layout = PianoKeyBindings::layout (UIConfiguration::instance().get_vkeybd_layout ());
	_keyboard_layout.set_layout (layout);
}

void
Grid::read_colors ()
{
	auto read_color = [] (Gdk::Color& color, const char* name) {
		color = gdk_color (UIConfiguration::instance ().color (name));
	};

	read_color (gtk_bases_color, "gtk_bases");
	read_color (beat_background_color, "tracker editor: beat background");
	read_color (bar_background_color, "tracker editor: bar background");
	read_color (background_color, "tracker editor: background");
	read_color (active_foreground_color, "tracker editor: active foreground");
	read_color (passive_foreground_color, "tracker editor: passive foreground");
	read_color (cursor_color, "tracker editor: cursor");
	read_color (current_row_color, "tracker editor: current row");
	read_color (current_edit_row_color, "tracker editor: current edit row");
	read_color (selection_color, "tracker editor: selection");

	/* The colour the auditioned row is painted with.  Themes shipped with
	 * Ardour define it as "tracker editor: preview row"; a user-customized
	 * colour file written before that alias existed does not, in which case
	 * fall back to orange instead of UIConfiguration's random colour for
	 * unknown names.
	 */
	bool preview_row_color_missing = false;
	preview_row_color = gdk_color (UIConfiguration::instance ().color ("tracker editor: preview row", &preview_row_color_missing));
	if (preview_row_color_missing) {
		preview_row_color = gdk_color (Gtkmm2ext::rgba_to_color (1.0, 0.65, 0.0, 1.0));
	}
}

void
Grid::set_rows_per_beat (uint16_t rpb, bool rfs) {
	pattern.update_position_etc (); // Required by set_rows_per_beat
	pattern.set_rows_per_beat (rpb, rfs);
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
Grid::set_param_enabled (MtiIdx mti, const IDParameter& id_param, bool enabled)
{
	pattern.set_param_enabled (mti, id_param, enabled);
}

bool
Grid::is_param_enabled (MtiIdx mti, const IDParameter& id_param) const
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
	std::string padded_val_str = TrackerUtils::pad (val_str, cursor.pos);
	size_t point_pos = TrackerUtils::point_position (padded_val_str);
	int ul_idx = point_pos - cursor.pos - (cursor.pos < 0 ? 0 : 1);
	return make_pair (padded_val_str, char_underline (ul_idx));
}

bool
Grid::is_int_param (MtiIdx mti, MriIdx mri, const IDParameter& id_param) const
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
Grid::to_path (RowIdx row_idx) const
{
	return TreeModel::Path (1U, row_idx);
}

int
Grid::get_row_offset (MtiIdx mti, MriIdx mri) const
{
	return pattern.row_offset[mti] + pattern.tps[mti]->midi_track_pattern ()->row_offset[mri];
}

int
Grid::get_row_size (MtiIdx mti, MriIdx mri) const
{
	return pattern.midi_region_pattern (mti, mri).nrows;
}

Gtk::TreeModel::Row
Grid::to_row (RowIdx row_idx) const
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
Grid::to_col (ColIdx col_idx)
{
	return get_column (col_idx);
}

const Gtk::TreeViewColumn*
Grid::to_col (ColIdx col_idx) const
{
	return get_column (col_idx);
}

bool
Grid::is_note_displayable (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	return pattern.is_note_displayable (row_idx, mti, mri, cgi);
}

bool
Grid::is_automation_displayable (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	return is_automation_displayable (row_idx, mti, mri, id_param);
}

bool
Grid::is_automation_displayable (RowIdx row_idx, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const
{
	return pattern.is_automation_displayable (row_idx, mti, mri, id_param);
}

void
Grid::follow_playhead (Temporal::timepos_t pos)
{
	if (skip_follow_playhead.empty()) { // Do not skip
		if (pattern.position <= pos && pos < pattern.end && pos != clock_pos) {
			RowIdx row_idx = pattern.row_at_time (pos);
			if (row_idx != cursor.row_idx) {
				if (is_cell_defined (row_idx, cursor.column)) {
					set_current_cursor (row_idx, cursor.column, false, false);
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
	time_column->add_attribute (time_cellrenderer->property_cell_background_gdk (), columns->_time_background_color);

	time_view.append_column (*time_column);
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
Grid::is_editable (ColIdx col_idx) const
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
Grid::is_visible (ColIdx col_idx) const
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
Grid::is_cell_defined (RowIdx row_idx, ColIdx col_idx)
{
	return is_cell_defined (to_path (row_idx), to_col (col_idx));
}

bool
Grid::is_cell_defined (RowIdx row_idx, const TreeViewColumn* col)
{
	return is_cell_defined (to_path (row_idx), col);
}

bool
Grid::is_cell_defined (const Gtk::TreeModel::Path& path, const TreeViewColumn* col)
{
	RowIdx row_idx = to_row_index (path);
	if (row_idx < 0) {
		return false;
	}
	MtiIdx mti = to_mti (col);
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
Grid::is_region_defined (const Gtk::TreeModel::Path& path, MtiIdx mti) const
{
	return is_region_defined (to_row_index (path), mti);
}

bool
Grid::is_region_defined (RowIdx row_idx, MtiIdx mti) const
{
	return pattern.is_region_defined (row_idx, mti);
}

bool
Grid::is_automation_defined (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const
{
	IDParameter id_param = get_id_param (mti, cgi);
	if (id_param == TrackerUtils::defaultIDParameter ()) {
		return false;
	}

	return pattern.is_automation_defined (row_idx, mti, id_param);
}

bool
Grid::is_cell_blank (RowIdx row_idx, const Gtk::TreeViewColumn* col)
{
	return is_cell_blank (to_path (row_idx), col);
}

bool
Grid::is_cell_blank (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col)
{
	if (!is_cell_defined (path, col))
		return false;

	MtiIdx mti = to_mti (col);
	CgiIdx cgi = to_cgi (col);
	if (0 <= mti && 0 <= cgi) {
		if (is_note_type (col)) {
			return !has_note (path, mti, cgi);
		} else {
			MriIdx mri = to_mri (path, col);
			return !has_automation_value (to_row_index (path), mti, mri, cgi);
		}
	}
	return false;
}

MtiIdx
Grid::to_mti (const TreeViewColumn* col) const
{
	const TrackerColumn* tc = dynamic_cast<const TrackerColumn*> (col);
	return tc ? tc->mti : MtiIdx (-1);
}

int
Grid::to_mri (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col) const
{
	MtiIdx mti = to_mti (col);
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
