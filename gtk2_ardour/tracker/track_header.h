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

#ifndef __ardour_tracker_track_header_h_
#define __ardour_tracker_track_header_h_

#include <ytkmm/box.h>
#include <ytkmm/frame.h>

#include "pbd/properties.h"
#include "pbd/signals.h"

#include "widgets/ardour_button.h"

#include "track_pattern.h"
#include "track_toolbar.h"

namespace Tracker {

class TrackerEditor;

class TrackHeader : public Gtk::Frame
{
public:
	TrackHeader (TrackerEditor& te, TrackPattern* tp, int mti);
	~TrackHeader ();

	int get_min_width () const;

	void update_name ();
	void update_color ();
	void set_selected (bool selected);

	TrackPtr track;
	TrackPattern* track_pattern;
	TrackToolbar* track_toolbar;

private:
	void property_changed (const PBD::PropertyChange& what_changed);
	void name_button_resized (Gtk::Allocation& alloc);
	bool on_expose_event (GdkEventExpose* ev);

	Gtk::VBox vbox;
	ArdourWidgets::ArdourButton name_button;
	PBD::ScopedConnectionList property_connections;
	bool _selected;
};

} // ~namespace tracker

#endif /* __ardour_tracker_super_header_h_ */
