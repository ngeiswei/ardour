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

#ifndef __ardour_tracker_tracker_editor_h_
#define __ardour_tracker_tracker_editor_h_

#include <cmath>
#include <vector>

// #include <gtkmm/box.h>
// #include <gtkmm/scrolledwindow.h>
// #include <gtkmm/table.h>

#include "gtkmm2ext/bindings.h"

#include "widgets/pane.h"

#include "evoral/types.h"

#include "ardour/automation_list.h"
#include "ardour/session_handle.h"

#include "ardour_window.h"
#include "editor.h"
#include "midi_time_axis.h"
#include "region_selection.h"

#include "tracker_context.h"

#include "audio_track_toolbar.h"
#include "grid.h"
#include "grid_header.h"
#include "grid_scroller_holder.h"
#include "main_toolbar.h"
#include "midi_track_toolbar.h"
#include "show_tracks_and_regions.h"

namespace Evoral {
	template<typename Time> class Note;
};

namespace MIDI {
namespace Name {
class MasterDeviceNames;
class CustomDeviceMode;
}
}

namespace ARDOUR {
	class MidiRegion;
	class MidiModel;
	class MidiTrack;
	class Session;
	class Processor;
};

namespace PBD {
	class Command;
}

class AutomationTimeAxisView;

namespace Tracker {

class TrackerEditor : public ArdourWindow, public TrackerContext
{
public:
	TrackerEditor (ARDOUR::Session*, RegionSelection& rs);
	~TrackerEditor ();

	void setup (RegionSelection& rs);

	void resize_width ();
	int update_min_width_hint ();

	// TrackerContext interface
	ARDOUR::Session* get_session () const;
	void begin_reversible_command (const std::string& name);
	void commit_reversible_command ();
	void add_command (PBD::Command* cmd);
	void set_dirty ();
	void begin_bulk_edit (const std::string& name);
	void end_bulk_edit ();
	bool bulk_edit_in_progress () const;
	void track_headers_changed ();

	void connect_track (TrackPtr track);
	void connect_midi_region (MidiRegionPtr midi_region);
	void connect_automation (AutomationControlPtr actl);

	// Build the track -> regions mapping from the current region selection.
	// Used by the model (Pattern) without it needing to know about
	// RegionView / RegionSelection.
	TrackRegionsMap build_regions_per_track () const;

	/** Give Ardour's binding system a chance to handle a key event.
	 *
	 * Used by Grid when its own note/navigation handling did not consume the
	 * key.  Tries the tracker's own window bindings first.  Modified keys are
	 * then relayed to the main window, where ARDOUR_UI activates the
	 * Editor/Editing and global bindings, while unmodified keys are only
	 * offered to Ardour's global bindings so that tracker note entry is not
	 * stolen by the main editor's single-key actions.  This does not
	 * propagate the event back to the tracker's focus widget, because Grid
	 * has already seen it.
	 */
	bool activate_ardour_binding (GdkEventKey* ev);

	void connect_midi_event ();
	void disconnect_midi_event ();

	sigc::connection midi_event_connection;

	// Coalesced deferred refresh after the visibility tree changes.
	sigc::connection tracks_regions_refresh_connection;

	// Tree signals are disconnected before the grid is torn down.
	sigc::connection show_tracks_changed_connection;

	// Purge cached pattern state when a tree track goes away.
	sigc::connection track_dropped_connection;

	ARDOUR::Session* session;

	// Reference to the unique editor
	PublicEditor& public_editor;

	// List of selected region considered at the creation of this class
	RegionSelection region_selection;

	ShowTracksAndRegions         show_tracks_and_regions;
	Gtk::ScrolledWindow          scroller;
	Grid                         grid;
	GridScrollerHolder           grid_scroller_holder;
	MainToolbar                  main_toolbar;
	GridHeader*                  grid_header;
	ArdourWidgets::HPane         content_pane;
	Gtk::VBox                    main_vbox;
	Gtk::HBox                    body_hbox;
	Gtk::VBox                    vbox;

	/** connection used to connect to model's ContentsChanged signal */
	// TODO: what does it mean?
	PBD::ScopedConnectionList content_connections;

protected:
	// Hide instead of destroying the window, so that Editor::_tracker_editor
	// remains a valid pointer.  The window is deleted when the session goes
	// away, or when the Editor is destroyed.
	bool on_delete_event (GdkEventAny*) override;

private:
	void set_region_selection (const RegionSelection&);
	TrackRegionsMap build_selected_regions_per_track () const;
	void tracks_regions_changed ();
	void setup_toolbars ();
	void setup_main_toolbar ();
	void setup_grid ();
	void setup_grid_header ();
	void setup_scroller ();
	void setup_vbox ();

	// Keep the grid and the frozen time column painting in the same frame
	// while the shared vertical adjustment changes.
	void freeze_scroll_updates ();
	void thaw_scroll_updates ();

	// bool on_key_press_event (GdkEventKey* event);

	void map_handler ();
	void unmap_handler ();

	// Show the cut/copy/paste popup menu on right click.
	bool window_button_press (GdkEventButton* ev);

public:
	// To not redo first time initialization when setup () is called again
	bool _first;

private:
	// True while a multi-cell edit (cut/paste) is being applied as one undo
	// transaction.
	bool _bulk_edit;

	// Width needed for the toolbar/content side, excluding the visibility
	// panel.  Used to choose the window's initial and minimum width.
	int _content_min_width;

	// Windows frozen by freeze_scroll_updates(), in nesting order.
	std::vector<Glib::RefPtr<Gdk::Window> > _frozen_scroll_windows;
};

// Determine the window name of a selection of regions.
std::string window_name (RegionSelection& rs);

} // ~namespace tracker

#endif /* __ardour_tracker_tracker_editor_h_ */
