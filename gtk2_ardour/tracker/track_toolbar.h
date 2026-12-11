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

#ifndef __ardour_tracker_track_toolbar_h_
#define __ardour_tracker_track_toolbar_h_

#include <ytkmm/box.h>
#include <ytkmm/separator.h>
#include <ytkmm/menu.h>
#include <ytkmm/checkmenuitem.h>
#include <ytkmm/menu_elems.h>

#include "widgets/ardour_button.h"

#include "ardour/midi_playlist.h"
#include "ardour/pannable.h"
#include "ardour/processor.h"

#include "midi_track_pattern.h"

namespace Tracker {

class TrackerEditor;
class Grid;
class MidiTrackToolbar;
class AudioTrackToolbar;
class ProcessorAutomationPattern;

class TrackToolbar : public Gtk::HBox
{
public:
	TrackToolbar (TrackerEditor& te, TrackPattern* tp, MtiIdx mti);
	~TrackToolbar ();

	typedef std::map<Evoral::Parameter, Gtk::CheckMenuItem*> ParameterMenuMap;
	typedef std::map<IDParameter, Gtk::CheckMenuItem*> ProcessorMenuMap;

	void setup ();

	/**
	 * Build the toolbar layout
	 */
	void setup_delay ();
	void setup_automation ();
	void setup_tooltips ();

	/**
	 * Triggered upon pressing the various buttons.
	 */
	bool visible_delay_press (GdkEventButton*);
	void automation_click ();

	/**
	 * Helpers for building automation menu.
	 */
	// Virtual: MidiTrackToolbar appends its own MIDI entries to the menu
	// built by the base class, and automation_click() must dispatch to it.
	virtual void build_automation_menu ();
	// Update the dynamic state of an already built menu.  Rebuilds only the
	// parts whose structure changed (currently the processor submenu).
	virtual void refresh_automation_menu ();
	void build_main_automation_menu (Gtk::Menu_Helpers::MenuList& items);
	virtual void build_show_hide_automations (Gtk::Menu_Helpers::MenuList& items);
	void setup_processor_menu_and_curves ();
	void add_processor_to_subplugin_menu (ProcessorAutomationPattern*);
	void processor_menu_item_toggled (IDParameter);

	/**
	 * Helpers to update automations
	 */
	virtual void show_all_automation ();
	virtual void show_existing_automation ();
	virtual void hide_all_automation ();
	// Show/hide gain, trim, mute and pan
	void show_all_main_automations ();
	void show_existing_main_automations ();
	void hide_main_automations ();
	// Show/hide processor automations
	void show_all_processor_automations ();
	void show_existing_processor_automations ();
	void hide_processor_automations ();

	/**
	 * Helpers to update buttons status display
	 */
	void update_visible_delay_button ();
	void update_automation_button ();

	bool is_midi_track_toolbar () const;
	bool is_audio_track_toolbar () const;
	const MidiTrackToolbar* midi_track_toolbar () const;
	MidiTrackToolbar* midi_track_toolbar ();
	const AudioTrackToolbar* audio_track_toolbar () const;
	AudioTrackToolbar* audio_track_toolbar ();

	virtual int get_min_width () const;

	void redisplay_grid ();

private:
	// Shared implementation of show_all_main_automations (true) and
	// hide_main_automations (false).
	void apply_main_automation_visibility (bool visible);

	// Shared implementation of the show_existing_main_automations items:
	// make the item reflect whether the automation is non-empty, then
	// update the corresponding column visibility.
	void show_existing_main_automation (Gtk::CheckMenuItem* item, const IDParameter& id_param, void (Grid::*update) (MtiIdx));

	// Shared implementation of the processor automation show/hide
	// helpers.  When only_existing is true, only automations with content
	// are shown.
	void set_all_processor_automation_visibility (bool visible, bool only_existing);

	// Shared implementation of the build_main_automation_menu items.  The
	// slot (e.g. gain_automation_item) is published *before* set_active ()
	// is called, because set_active () can emit toggled, whose handler reads
	// that member: it must never observe the item of the previously built
	// (and already deleted) menu.
	Gtk::CheckMenuItem* build_main_automation_menu_item (Gtk::Menu_Helpers::MenuList& items, const std::string& label, void (Grid::*update) (MtiIdx), bool active, Gtk::CheckMenuItem*& slot);

	// Refresh the check states of the persistent main automation items.
	void refresh_main_automation_items ();
	// Show or hide the processor submenu depending on whether it has entries.
	void update_processor_automation_item ();
	// True if the processor submenu no longer matches the automation registry.
	bool processor_menu_needs_rebuild () const;

public:
	TrackerEditor& tracker_editor;
	TrackPtr track;
	TrackPattern* track_pattern;
	size_t track_index;
	Grid& grid;

	int spacing;

	ArdourWidgets::ArdourButton  visible_delay_button;
	bool                         visible_delay;
	Gtk::VSeparator              automation_separator;
	ArdourWidgets::ArdourButton  automation_button;
	Gtk::Menu                    subplugin_menu;
	Gtk::Menu*                   automation_action_menu;
	Gtk::Menu*                   controller_menu;
	Gtk::MenuItem*               _processor_automation_separator;
	Gtk::MenuItem*               _processor_automation_item;

	/** processor ID and parameter -> menu item map for plugin automation */
	ProcessorMenuMap _processor_menu_items;
	/** parameter -> menu item map for the controller menu */
	ParameterMenuMap _controller_menu_map;

	Gtk::CheckMenuItem* gain_automation_item;
	Gtk::CheckMenuItem* trim_automation_item;
	Gtk::CheckMenuItem* mute_automation_item;
	Gtk::CheckMenuItem* pan_automation_item;
};

} // ~namespace tracker

#endif /* __ardour_tracker_track_toolbar_h_ */
