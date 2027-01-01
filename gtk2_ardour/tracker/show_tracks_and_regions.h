/*
 * Copyright (C) 2026 Nil Geisweiller <ngeiswei@gmail.com>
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

#ifndef __ardour_tracker_show_tracks_and_regions_h_
#define __ardour_tracker_show_tracks_and_regions_h_

#include <map>
#include <memory>
#include <string>

#include <sigc++/signal.h>

#include <ytkmm/frame.h>
#include <ytkmm/scrolledwindow.h>
#include <ytkmm/treestore.h>
#include <ytkmm/treeview.h>

#include "tracker_utils.h"

namespace ARDOUR {
class Session;
}

namespace Tracker {

class TrackerEditor;

/**
 * Tracker-local visibility tree for audio/MIDI tracks and MIDI regions.
 *
 * Track checkboxes and region checkboxes are independent. Unchecking a track
 * only hides the track from the tracker; its region check states are kept, so
 * checking the track again restores the same regions.
 */
class ShowTracksAndRegions : public Gtk::Frame
{
public:
	explicit ShowTracksAndRegions (TrackerEditor&);
	~ShowTracksAndRegions ();

	void set_session (ARDOUR::Session* session);

	// Rebuild the whole tree from the current region selection. This is the
	// reset path used when the tracker is opened or reopened.
	void reset (const TrackRegionsMap& selected_regions_per_track);

	bool initialized () const { return _initialized; }

	// Build the pattern input from the current checkbox states.
	TrackRegionsMap build_regions_per_track () const;

	// Emitted when a track or region checkbox changes. Not emitted during
	// reset().
	sigc::signal<void> changed;

private:
	struct Columns : public Gtk::TreeModel::ColumnRecord {
		Columns () {
			add (visible);
			add (color);
			add (name);
			add (track);
			add (region);
		}

		Gtk::TreeModelColumn<bool>        visible;
		Gtk::TreeModelColumn<std::string> color;
		Gtk::TreeModelColumn<std::string> name;
		Gtk::TreeModelColumn<TrackPtr>    track;
		Gtk::TreeModelColumn<RegionPtr>   region;
	};

	void on_visible_toggled (const std::string& path);

	ARDOUR::Session* session;
	Columns columns;
	Glib::RefPtr<Gtk::TreeStore> model;
	Gtk::TreeView tree_view;
	Gtk::ScrolledWindow scroller;

	// Selected audio-track regions. Audio regions are not represented in the
	// tracker, but their extent still determines the visible time range.
	std::map<TrackPtr, RegionSeq, std::owner_less<TrackPtr> > audio_extent_regions;

	bool _initialized;
	bool _suppress_changed;
};

} // ~namespace Tracker

#endif /* __ardour_tracker_show_tracks_and_regions_h_ */
