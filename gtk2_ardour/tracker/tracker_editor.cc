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

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

#include <boost/algorithm/string.hpp>

#include "pbd/file_utils.h"
#include "pbd/memento_command.h"

#include <ytkmm/cellrenderercombo.h>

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
#include "ardour/session.h"
#include "ardour/tempo.h"

#include "axis_view.h"
#include "ardour_ui.h"
#include "editor.h"
#include "midi_region_view.h"
#include "note_player.h"
#include "ui_config.h"
#include "utils.h"

#include "midi_track_toolbar.h"
#include "tracker_editor.h"
#include "tracker_utils.h"

using namespace std;
using namespace Gtk;
using namespace Gtkmm2ext;
using namespace Glib;
using namespace ARDOUR;
using namespace ARDOUR_UI_UTILS;
using namespace PBD;
using namespace Editing;

namespace Tracker {

///////////////////
// TrackerEditor //
///////////////////

// TODO: fix grid focus (use get_focus () to gather information on which widget
//       has a current focus)

TrackerEditor::TrackerEditor (Session* s, RegionSelection& rs)
	: ArdourWindow ("")
	, session (s)
	, public_editor (dynamic_cast<RouteTimeAxisView&> (rs.front ()->get_time_axis_view ()).editor ())
	, region_selection (rs)
	, show_tracks_and_regions (*this)
	, grid (*this)
	, grid_scroller_holder (grid, scroller)
	, main_toolbar (*this)
	, grid_header (0)
	, _first (true)
	, _bulk_edit (false)
	, _content_min_width (0)
{
	set_session (s);

	show_tracks_and_regions.set_session (s);
	show_tracks_changed_connection = show_tracks_and_regions.changed.connect (
		sigc::mem_fun (*this, &TrackerEditor::tracks_regions_changed));
	track_dropped_connection = show_tracks_and_regions.track_dropped.connect (
		[this] (TrackPtr track) { grid.forget_track (track); });

	// The toplevel window's client-area GdkWindow is realized without
	// GDK_BUTTON_PRESS_MASK (only the frame window gets it), so clicks on
	// no-window children (labels, separators, empty areas) would otherwise
	// never reach window_button_press().  Select for button press/release so
	// that the right-click popup menu works anywhere on the window.
	add_events (Gdk::BUTTON_PRESS_MASK | Gdk::BUTTON_RELEASE_MASK);

	signal_map ().connect (sigc::mem_fun (*this, &TrackerEditor::map_handler));
	signal_unmap ().connect (sigc::mem_fun (*this, &TrackerEditor::unmap_handler));
	signal_button_press_event ().connect (sigc::mem_fun (*this, &TrackerEditor::window_button_press), false);
}

TrackerEditor::~TrackerEditor ()
{
	// Stop callbacks that could otherwise reach the grid while it is being
	// torn down.
	midi_event_connection.disconnect ();
	tracks_regions_refresh_connection.disconnect ();
	show_tracks_changed_connection.disconnect ();
	track_dropped_connection.disconnect ();
	content_connections.drop_connections ();

	delete grid_header;
}

bool
TrackerEditor::on_delete_event (GdkEventAny*)
{
	// Keep the object alive: Editor owns it and reuses it the next time the
	// tracker is opened.  It is deleted on session change or editor teardown.
	hide ();
	return true;
}

ARDOUR::Session*
TrackerEditor::get_session () const
{
	return session;
}

void
TrackerEditor::begin_reversible_command (const std::string& name)
{
	public_editor.begin_reversible_command (name);
}

void
TrackerEditor::commit_reversible_command ()
{
	public_editor.commit_reversible_command ();
}

void
TrackerEditor::add_command (PBD::Command* cmd)
{
	if (session) {
		session->add_command (cmd);
	}
}

void
TrackerEditor::set_dirty ()
{
	if (session) {
		session->set_dirty ();
	}
}

void
TrackerEditor::begin_bulk_edit (const std::string& name)
{
	if (_bulk_edit) {
		return;
	}
	_bulk_edit = true;
	begin_reversible_command (name);
}

void
TrackerEditor::end_bulk_edit ()
{
	if (!_bulk_edit) {
		return;
	}
	_bulk_edit = false;

	// Editor::commit_reversible_command() always adds a SelectionMemento, so
	// an empty edit would otherwise create a useless undo step.
	if (session && !session->collected_undo_commands ()) {
		public_editor.abort_reversible_command ();
	} else {
		commit_reversible_command ();
	}
}

bool
TrackerEditor::bulk_edit_in_progress () const
{
	return _bulk_edit;
}

void
TrackerEditor::track_headers_changed ()
{
	if (grid_header) {
		grid_header->setup_track_headers ();
	}
}

TrackRegionsMap
TrackerEditor::build_regions_per_track () const
{
	if (show_tracks_and_regions.initialized ()) {
		return show_tracks_and_regions.build_regions_per_track ();
	}

	return build_selected_regions_per_track ();
}

TrackRegionsMap
TrackerEditor::build_selected_regions_per_track () const
{
	TrackRegionsMap regions_per_track;
	for (RegionSelection::const_iterator it = region_selection.begin (); it != region_selection.end (); ++it) {
		RegionPtr region = (*it)->region ();
		RouteTimeAxisView* tav = dynamic_cast<RouteTimeAxisView*> (&(*it)->get_time_axis_view ());
		if (tav) {
			regions_per_track[tav->track ()].push_back (region);
		}
	}
	return regions_per_track;
}

void
TrackerEditor::tracks_regions_changed ()
{
	if (tracks_regions_refresh_connection.connected ()) {
		return;
	}

	// Let the tree toggle signal finish before replacing the grid model, the
	// columns and the track headers. Doing that synchronously from inside the
	// cell-renderer callback can leave the views without a scheduled repaint.
	tracks_regions_refresh_connection = Glib::signal_idle ().connect ([this] {
		grid.refresh_structure (build_regions_per_track ());
		track_headers_changed ();
		return false;
	});
}

bool
TrackerEditor::activate_ardour_binding (GdkEventKey* ev)
{
	ARDOUR_UI* ui = ARDOUR_UI::instance ();

	if (!ui || ui->loading_session ()) {
		return false;
	}

	Gtkmm2ext::KeyboardKey key (ev->state, ev->keyval);

	/* Give the tracker's own (window-level) bindings the first chance.  The
	 * tracker window is the only widget in this window hierarchy that carries
	 * an ARDOUR binding set, and walking up from the focused widget always
	 * reaches it, so there is no need to duplicate that search here. */
	Gtkmm2ext::BindingSet* tracker_bindings = reinterpret_cast<Gtkmm2ext::BindingSet*> (
		g_object_get_data (G_OBJECT (gobj ()), Gtkmm2ext::ARDOUR_BINDING_KEY));

	if (tracker_bindings) {
		for (Gtkmm2ext::Bindings* binding : *tracker_bindings) {
			if (binding->activate (key, Gtkmm2ext::Bindings::Press)) {
				return true;
			}
		}
	}

	const guint mod_mask = Gtkmm2ext::Keyboard::RelevantModifierKeyMask & ~(guint) Gdk::SHIFT_MASK;

	if (ev->state & mod_mask) {
		/* Modified keys can also drive the main editor's own and shared
		 * bindings (undo/redo, etc.).  Relay them to the main window, which is
		 * where ARDOUR_UI keeps the Editor/Editing tab bindings and the global
		 * bindings.  Do not do this for unmodified keys: the main editor has
		 * many single-key actions that would steal tracker note entry. */
		return ARDOUR_UI_UTILS::relay_key_press (ev, &ui->main_window ());
	}

	/* Unmodified keys: only Ardour's global bindings.  The tracker-local
	 * bindings above and the grid's own note/navigation handling take
	 * precedence. */
	Gtkmm2ext::Bindings* global_bindings = ui->global_bindings;
	return global_bindings && global_bindings->activate (key, Gtkmm2ext::Bindings::Press);
}

void TrackerEditor::setup (RegionSelection& rs)
{
	set_region_selection (rs);
	set_title (window_name (rs));

	show_tracks_and_regions.reset (build_selected_regions_per_track ());

	setup_grid ();
	setup_scroller ();
	setup_toolbars ();
	setup_grid_header ();

	// Make the tracker editor's configurable keybindings active while the
	// window has focus.  Only needs to be done once.
	if (_first && main_toolbar.bindings) {
		set_widget_bindings (*this, *main_toolbar.bindings, ARDOUR_BINDING_KEY);
	}

	grid.redisplay_grid_direct_call ();

	setup_vbox ();

	set_size_request (-1, 800);

	set_focus (grid);
	// raise (); // TODO: crashes ardour, maybe it would be effective otherwise for getting the focus

	show ();

	if (_first)
		grid.setup_init_cursor ();

	// To align header and grid
	grid.redisplay_grid_direct_call ();

	_first = false;
}

void
TrackerEditor::connect_track (TrackPtr track)
{
	track->playlist ()->ContentsChanged.connect (content_connections, invalidator (*this),
	                                             boost::bind (&Grid::redisplay_grid_connect_call, &grid),
	                                             gui_context ());

	// The plain track-boundary lines and dashed region boundaries are drawn
	// from the track colour by Grid::on_grid_expose().
	track->presentation_info ().PropertyChanged.connect (content_connections, invalidator (*this),
	                                                     [this] (const PBD::PropertyChange& what_changed) {
		                                                     if (what_changed.contains (Properties::color)) {
			                                                     grid.queue_draw ();
		                                                     }
	                                                     },
	                                                     gui_context ());

	track->processors_changed.connect (content_connections, invalidator (*this),
	                                   [this, track] (ARDOUR::RouteProcessorChange) {
		                                   for (const auto& tp : grid.pattern.tps) {
			                                   if (tp->track == track) {
				                                   tp->track_all_automations_pattern.setup_processors_automation_controls ();
			                                   }
		                                   }
		                                   grid.remove_missing_processor_automations (track);
		                                   grid.redisplay_grid_connect_call ();
	                                   },
	                                   gui_context ());
}

void
TrackerEditor::connect_midi_region (MidiRegionPtr midi_region)
{
	// TODO: optimize, maybe could call a more direct method than
	// redisplay_grid_connect_call.

	// Changing midi content re-render the grid
	midi_region->model ()->ContentsChanged.connect (content_connections, invalidator (*this),
	                                                boost::bind (&Grid::redisplay_grid_connect_call, &grid),
	                                                gui_context ());

	// Changing the region time zone re-render the grid
	midi_region->PropertyChanged.connect (content_connections, invalidator (*this),
	                                      boost::bind (&Grid::redisplay_grid_connect_call, &grid),
	                                      gui_context ());
}

void
TrackerEditor::connect_automation (AutomationControlPtr actl)
{
	// TODO: call a more direct redisplay method than redisplay_grid to speed up redisplay
	AutomationListPtr alist = actl->alist ();
	if (alist) {
		alist->StateChanged.connect (content_connections, invalidator (*this),
		                             std::bind (&Grid::redisplay_grid_connect_call, &grid),
		                             gui_context ());
		alist->InterpolationChanged.connect (content_connections, invalidator (*this),
		                                     std::bind (&Grid::redisplay_grid_connect_call, &grid),
		                                     gui_context ());
	}
}

void
TrackerEditor::connect_midi_event ()
{
	grid.set_step_editing_current_track ();
	midi_event_connection = Glib::signal_timeout().connect (sigc::mem_fun (grid, &Grid::step_editing_check_midi_event), 20);
}

void
TrackerEditor::disconnect_midi_event ()
{
	grid.unset_step_editing_current_track ();
	midi_event_connection.disconnect ();
}

void
TrackerEditor::map_handler ()
{
	// Resume step-editing MIDI input when the window becomes visible again.
	// The step-edit cursor underline will be redrawn by the next cursor move.
	if (main_toolbar.step_edit ()) {
		connect_midi_event ();
	}
}

void
TrackerEditor::unmap_handler ()
{
	// Stop step-editing MIDI input while the window is not visible.
	disconnect_midi_event ();
}

bool
TrackerEditor::window_button_press (GdkEventButton* ev)
{
	// Show the cut/copy/paste popup menu on right click anywhere on the window.
	// The grid handles its own right clicks, so this only fires for the areas
	// around it (toolbar, headers, etc.).
	if (ev->button == 3) {
		main_toolbar.popup_clipboard_menu (ev);
		return true;
	}
	return false;
}

int
TrackerEditor::update_min_width_hint ()
{
	const float ui_scale = std::max (1.f, UIConfiguration::instance ().get_ui_scale ());
	const int panel_min_width = std::max (120, (int) rint (120 * ui_scale));
	const int divider_width = std::max (1, (int) rint (ui_scale));

	int min_width = _content_min_width + 2 * vbox.get_border_width ();
	if (show_tracks_and_regions.get_visible ()) {
		min_width += panel_min_width + divider_width;
	}

	Gdk::Geometry geom;
	geom.min_width = min_width;
	geom.min_height = -1;
	set_geometry_hints (*this, geom, Gdk::HINT_MIN_SIZE);

	return min_width;
}

void
TrackerEditor::resize_width ()
{
	// Only fit the window to the content width during the initial setup.
	// After that, the user controls the width and the grid's horizontal
	// scroller shows a scrollbar for the overflowing columns, so we must not
	// snap the window back on later column changes.
	if (!_first) {
		return;
	}

	Gtk::Widget* child = get_child ();
	if (!child) {
		// The child (vbox) is added in setup_vbox(), which runs after the
		// first redisplay_grid_direct_call() in TrackerEditor::setup().
		return;
	}
	Gtk::Requisition req = child->size_request ();
	int width, height;
	get_size (width, height);
	// Only resize when the required width actually differs from the current
	// one: resize_width () is called several times per redisplay and each
	// resize triggers a window relayout.
	if (req.width != width) {
		resize (req.width, height);
	}
}

void
TrackerEditor::set_region_selection (const RegionSelection& rs)
{
	region_selection = rs;
	// Replace by the following code if you want to add up the new selection instead of replace the previous one
	// for (RegionSelection::const_iterator it = rs.begin (); it != rs.end (); ++it) {
	// 	region_selection.add (*it);
	// }
}

void
TrackerEditor::setup_grid ()
{
	grid.setup ();
}

void
TrackerEditor::setup_toolbars ()
{
	if (!_first) {
		return;
	}

	main_toolbar.setup ();
}

void
TrackerEditor::setup_grid_header ()
{
	if (grid_header) {
		grid_header->setup_track_headers ();
	} else {
		grid_header = new GridHeader (*this);
	}
}

void
TrackerEditor::setup_scroller ()
{
	if (!_first) {
		return;
	}

	// The grid and the frozen time column are two separate GtkTreeViews
	// sharing the same vertical adjustment.  GTK processes each TreeView's
	// scroll/paint immediately from its value-changed handler, which can
	// paint the grid one frame before the time column.  Freeze the toplevel
	// window for the duration of the adjustment signal (including all of
	// GTK's own handlers) and thaw it afterwards, so both views are painted
	// together by the next GDK update pass.
	//
	// The freeze handler must be connected before scroller.add(grid), which
	// is what connects the grid's own value-changed handler.
	Gtk::Adjustment* vadjustment = scroller.get_vadjustment ();
	vadjustment->signal_value_changed ().connect (sigc::mem_fun (*this, &TrackerEditor::freeze_scroll_updates), false);
	vadjustment->signal_value_changed ().connect (sigc::mem_fun (*this, &TrackerEditor::thaw_scroll_updates), true);

	scroller.add (grid);
	scroller.set_policy (POLICY_AUTOMATIC, POLICY_AUTOMATIC);
	// Let the scroller shrink with the tracker window. Its grid content is
	// accessed through the horizontal scrollbar instead of forcing the whole
	// left column wider than its allocation.
	scroller.set_size_request (0, -1);
	scroller.show ();

	// Keep the frozen time column vertically in sync with the grid.
	grid.time_view.set_vadjustment (*vadjustment);
}

void
TrackerEditor::freeze_scroll_updates ()
{
	Glib::RefPtr<Gdk::Window> window = get_window ();
	if (window) {
		window->freeze_updates ();
		_frozen_scroll_windows.push_back (window);
	}
}

void
TrackerEditor::thaw_scroll_updates ()
{
	if (_frozen_scroll_windows.empty ()) {
		return;
	}

	Glib::RefPtr<Gdk::Window> window = _frozen_scroll_windows.back ();
	_frozen_scroll_windows.pop_back ();
	window->thaw_updates ();
}

void
TrackerEditor::setup_vbox ()
{
	if (!_first) {
		return;
	}

	// Frozen time column on the left, scrollable grid on the right.
	grid.time_view.show ();
	body_hbox.show ();
	body_hbox.pack_start (grid.time_view, false, false);

	// Vertical line separating the time column from the track columns.
	Gtk::VSeparator* time_separator = Gtk::manage (new Gtk::VSeparator ());
	time_separator->show ();
	body_hbox.pack_start (*time_separator, false, false);

	body_hbox.pack_start (grid_scroller_holder, true, true);

	// The visibility tree sits to the right of the main toolbar and grid, so
	// its top uses the space left at the end of the two toolbar rows.
	main_vbox.show ();
	main_vbox.pack_start (main_toolbar, false, false);

	// Match the vertical gap between the two main-toolbar rows.
	Gtk::VBox* toolbar_header_gap = Gtk::manage (new Gtk::VBox ());
	toolbar_header_gap->set_size_request (-1, main_toolbar.spacing);
	toolbar_header_gap->show ();
	main_vbox.pack_start (*toolbar_header_gap, false, false);

	main_vbox.pack_start (*grid_header, false, true);
	main_vbox.pack_start (body_hbox, true, true);

	Gtk::Requisition toolbar_req = main_toolbar.size_request ();
	_content_min_width = toolbar_req.width;
	const float ui_scale = std::max (1.f, UIConfiguration::instance ().get_ui_scale ());
	const int panel_min_width = std::max (120, (int) rint (120 * ui_scale));
	const int divider_width = std::max (1, (int) rint (ui_scale));
	// Start with the smallest useful panel, so the panel's left edge sits just
	// after the toolbar at the initial window width. Widening the window then
	// gives the extra space to the grid and panel according to this fraction.
	const float initial_fract = std::min (
		0.8f,
		(float) toolbar_req.width / (float) (toolbar_req.width + panel_min_width));

	content_pane.add (main_vbox);
	content_pane.add (show_tracks_and_regions);
	content_pane.set_divider_width (divider_width);
	content_pane.set_check_divider_position (true);
	content_pane.set_child_minsize (main_vbox, toolbar_req.width);
	content_pane.set_child_minsize (show_tracks_and_regions, panel_min_width);
	content_pane.set_divider (0, initial_fract);
	content_pane.show ();

	vbox.show ();
	vbox.set_spacing (6);
	vbox.set_border_width (6);
	vbox.pack_start (content_pane, true, true);
	add (vbox);

	// Keep the whole main toolbar visible. The visibility panel only
	// contributes when it is shown.
	update_min_width_hint ();

	// The toolbar's size request can be larger than the actual right edge of
	// its visible contents (notably before the first realization). Once the
	// first layout has happened, align the pane with the real toolbar content
	// so the panel does not keep an artificial gap.
	Glib::signal_idle ().connect_once ([this] {
		int content_width = 0;

		// Widget allocations in this gtkmm build are in the same window
		// coordinate system, so use the right edge of the rightmost visible
		// toolbar child relative to main_vbox. This avoids both double-counting
		// the row offset and trusting a toolbar width that includes trailing
		// empty space.
		const int base_x = main_vbox.get_allocation ().get_x ();
		const auto rows = main_toolbar.get_children ();
		for (auto row : rows) {
			if (!row->get_visible ()) {
				continue;
			}

			Gtk::Container* row_container = dynamic_cast<Gtk::Container*> (row);
			if (!row_container) {
				continue;
			}

			const auto children = row_container->get_children ();
			for (auto child : children) {
				if (!child->get_visible ()) {
					continue;
				}
				const Gtk::Allocation child_alloc = child->get_allocation ();
				content_width = std::max (
					content_width,
					child_alloc.get_x () + child_alloc.get_width () - base_x);
			}
		}

		if (content_width > 0) {
			_content_min_width = content_width;
			content_pane.set_child_minsize (main_vbox, content_width);
			content_pane.queue_resize ();

			const int min_width = update_min_width_hint ();
			int width, height;
			get_size (width, height);
			if (width > min_width) {
				resize (min_width, height);
			}
		}
	});
}

string
window_name (RegionSelection& rs)
{
	string wn ("Tracker Editor:");
	static const unsigned wn_max_size = 64;
	for (RegionSelection::const_iterator it = rs.begin (); it != rs.end (); ++it) {
		wn += " ";
		if (wn.size () <= wn_max_size) {
			RegionPtr region = (*it)->region ();
			wn += region->name ();
		} else {
			wn += "...";
			break;
		}
	}
	return wn;
}

} // ~namespace tracker
