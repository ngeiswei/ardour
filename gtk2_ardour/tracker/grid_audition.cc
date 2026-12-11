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
Grid::play_note (MtiIdx mti, uint8_t pitch)
{
	uint8_t ch = tracker_editor.main_toolbar.channel_spinner.get_value_as_int () - 1;
	uint8_t vel = tracker_editor.main_toolbar.velocity_spinner.get_value_as_int ();
	play_note (mti, pitch, ch, vel);
}

void
Grid::play_note (MtiIdx mti, uint8_t pitch, uint8_t ch, uint8_t vel)
{
	uint8_t event[3];
	event[0] = (MIDI_CMD_NOTE_ON | ch);
	event[1] = pitch;
	event[2] = vel;
	send_live_midi_event (mti, event);

	pressed_keys_pitch_to_channel[pitch] = ch;
}

void
Grid::release_note (MtiIdx mti, uint8_t pitch)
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
Grid::send_live_midi_event (MtiIdx mti, const uint8_t* buf)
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
Grid::show_preview_row (RowIdx row_idx)
{
	Gtk::TreeModel::Row row = to_row (row_idx);

	if (!row) {
		return;
	}

	_preview_row_idx = row_idx;
	redisplay_row_background_color (row, row_idx, preview_row_color);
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

	if (row_idx == cursor.row_idx) {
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

	int const row_idx = cursor.row_idx;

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
