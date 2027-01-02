/*
 * Copyright (C) 2018-2019 Nil Geisweiller <ngeiswei@gmail.com>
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

#include "pbd/i18n.h"

#include <glibmm/main.h>

#include "grid_header.h"
#include "tracker_editor.h"

using namespace Tracker;

GridHeader::GridHeader (TrackerEditor& te)
	: tracker_editor (te)
	, time_header (te)
	, track_header_hadjustment (0, 0, 0)
	, track_header_vadjustment (0, 0, 0)
	, track_header_viewport (track_header_hadjustment, track_header_vadjustment)
{
	time_header.show ();
	pack_start (time_header, Gtk::PACK_SHRINK);

	// Vertical line separating the time column from the track columns.
	Gtk::VSeparator* time_separator = Gtk::manage (new Gtk::VSeparator ());
	time_separator->show ();
	pack_start (*time_separator, false, false);

	track_headers_hbox.show ();
	track_header_viewport.add (track_headers_hbox);
	track_header_viewport.set_shadow_type (Gtk::SHADOW_NONE);
	// Do not let the track-header strip force the whole tracker window to its
	// full content width. The viewport clips the headers and stays synced to
	// the grid's horizontal scrollbar, so the grid/header can shrink and the
	// columns scroll instead.
	track_header_viewport.set_size_request (0, -1);
	track_header_viewport.show ();
	pack_start (track_header_viewport, Gtk::PACK_EXPAND_WIDGET);

	setup_track_headers ();
	show ();

	// Re-align the headers whenever the Grid (TreeView) has been
	// laid out with a new size, e.g. after the user resizes the
	// tracker window. Without this, the headers would stay at their
	// previous size_request while the columns reflow, leaving them
	// misaligned until the next redisplay. align_deferred() coalesces
	// successive calls, so even a stream of size-allocate signals
	// (e.g. during a continuous resize drag) results in a single
	// alignment once the layout has settled.
	grid_size_allocate_connection = tracker_editor.grid.signal_size_allocate ().connect (
		[this] (Gtk::Allocation&) { align_deferred (); });

	// Mirror the grid scroller's horizontal scroll position on the
	// track-header viewport so they always stay aligned.
	hadjustment_connection = tracker_editor.scroller.get_hadjustment ()->signal_value_changed ().connect (
		sigc::mem_fun (*this, &GridHeader::sync_hadjustment));
	sync_hadjustment ();
}

void
GridHeader::sync_hadjustment ()
{
	double v = tracker_editor.scroller.get_hadjustment ()->get_value ();
	if (track_header_hadjustment.get_value () != v) {
		track_header_hadjustment.set_value (v);
	}
}

void
GridHeader::setup_track_headers ()
{
	// Rebuild the headers whenever the track set or order changed.  The
	// pattern may now shrink or reorder its track patterns, so simply
	// appending new headers and hiding old ones is no longer sufficient.
	bool rebuild = track_headers.size () != tracker_editor.grid.pattern.tps.size ();
	for (size_t mti = 0; !rebuild && mti < track_headers.size (); mti++) {
		if (track_headers[mti]->track !=
		    tracker_editor.grid.pattern.tps[mti]->track) {
			rebuild = true;
		}
	}

	if (rebuild) {
		for (auto& track_header : track_headers) {
			track_headers_hbox.remove (*track_header);
		}
		track_headers.clear ();

		for (size_t mti = 0; mti < tracker_editor.grid.pattern.tps.size (); mti++) {
			TrackPattern* tp = tracker_editor.grid.pattern.tps[mti].get ();
			track_headers.push_back (std::make_unique<TrackHeader> (tracker_editor, tp, mti));
			track_headers_hbox.pack_start (*track_headers.back (), Gtk::PACK_SHRINK);
		}
	} else {
		// No structural change: only update visibility.
		for (size_t mti = 0; mti < tracker_editor.grid.pattern.tps.size (); mti++) {
			if (tracker_editor.grid.pattern.tps[mti]->enabled) {
				track_headers[mti]->show ();
			} else {
				track_headers[mti]->hide ();
			}
		}
	}

	set_selected_track (tracker_editor.grid.current_tp);

	if (rebuild) {
		queue_redraw ();
	}
}

void
GridHeader::set_selected_track (TrackPattern* tp)
{
	for (auto& track_header : track_headers) {
		track_header->set_selected (track_header->track_pattern == tp);
	}
}

void
GridHeader::queue_redraw ()
{
	queue_resize ();
	queue_draw ();

	time_header.queue_resize ();
	time_header.queue_draw ();

	track_header_viewport.queue_resize ();
	track_header_viewport.queue_draw ();

	track_headers_hbox.queue_resize ();
	track_headers_hbox.queue_draw ();

	for (auto& track_header : track_headers) {
		track_header->queue_resize ();
		track_header->queue_draw ();
	}
}

GridHeader::~GridHeader ()
{
	hadjustment_connection.disconnect ();
	grid_size_allocate_connection.disconnect ();
	align_deferred_connection.disconnect ();
}

void
GridHeader::set_time_header_size (int width, int height)
{
	time_header.set_size_request (width, height);
}

void
GridHeader::set_track_header_size (int mti, int width, int height)
{
	width = std::max (width, track_headers[mti]->get_min_width ());
	track_headers[mti]->set_size_request (width, height);
}

void
GridHeader::align ()
{
	int track_separator_width = tracker_editor.grid.get_track_separator_width ();
	int time_width = tracker_editor.grid.get_time_width ();
	set_spacing (0);
	track_headers_hbox.set_spacing (track_separator_width);
	set_time_header_size (time_width);

	// Align each track header and its neutral right padding column to the
	// track's content width in a single pass, so the header and the grid
	// columns are always the same width.  Computing the target from the
	// content width (excluding the padding column) avoids reading a stale
	// padding width, which previously left the headers misaligned after a
	// resize.
	for (size_t mti = 0; mti < tracker_editor.grid.pattern.tps.size (); mti++) {
		int content_width = tracker_editor.grid.get_track_content_width (mti);
		int min_width = track_headers[mti]->get_min_width ();
		int padding_width = std::max (0, min_width - content_width);
		tracker_editor.grid.set_right_padding_width (mti, padding_width);
		set_track_header_size (mti, content_width + padding_width);
	}

	// Column widths may have changed: let the scroller holder recompute how
	// much of the available width the grid actually needs, and repaint the
	// plain track-boundary lines at their new positions.
	tracker_editor.grid_scroller_holder.queue_resize ();
	tracker_editor.grid.queue_draw ();
}

void
GridHeader::align_deferred ()
{
	// Re-schedule rather than coalescing into an already pending idle.  A
	// column visibility change resets the column width to zero and queues a
	// TreeView resize; if an older idle (scheduled before that change) were
	// kept, it would run first and align() would read the transient zero
	// width, making the track padding column over-wide until the next window
	// resize.  Pushing the idle to the back of the queue makes it run after
	// the resize caused by the latest visibility change.
	align_deferred_connection.disconnect ();
	align_deferred_connection = Glib::signal_idle ().connect (
		[this] () {
			// Returning false disconnects the idle handler, so the
			// next align_deferred() schedules a fresh one.
			align ();
			return false;
		});
}
