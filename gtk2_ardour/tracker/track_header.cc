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

#include <iostream>

#include <cairomm/context.h>

#include "gtkmm2ext/colors.h"
#include "gtkmm2ext/gui_thread.h"
#include "gtkmm2ext/utils.h"

#include "ui_config.h"

#include "widgets/tooltips.h"

#include "ardour/presentation_info.h"
#include "ardour/session_object.h"

#include "audio_track_toolbar.h"
#include "midi_track_toolbar.h"
#include "track_header.h"
#include "tracker_editor.h"

using namespace Tracker;

TrackHeader::TrackHeader (TrackerEditor& te, TrackPattern* tp, int mti)
	: track (tp->track)
	, track_pattern (tp)
	, track_toolbar (nullptr)
	, _selected (false)
{
	// Instantiate TrackToolbar
	if (tp->is_midi_track_pattern ()) {
		track_toolbar = new MidiTrackToolbar (te, *tp->midi_track_pattern (), mti);
	} else if (tp->is_audio_track_pattern ()) {
		track_toolbar = new AudioTrackToolbar (te, *tp->audio_track_pattern (), mti);
	} else {
		std::cerr << "[ERROR] TrackHeader::TrackHeader track type not implemented" << std::endl;
	}

	// The name sits in a coloured rectangle above the toolbar, matching the
	// Cue strip name: the button body uses the track colour, draws a convex
	// gradient, and selects a contrasting text colour automatically.
	name_button.set_name ("mixer strip button");
	name_button.set_text_ellipsize (Pango::ELLIPSIZE_END);
	name_button.set_sizing_text ("MMMM");
	name_button.set_size_request (0, -1);
	update_name ();
	update_color ();
	name_button.signal_size_allocate ().connect (
		sigc::mem_fun (*this, &TrackHeader::name_button_resized));
	name_button.show ();

	// The selected contour is continued through the grid column headers and
	// the grid rows by Grid::on_grid_expose().  Here we draw the top and side
	// edges and remove the frame's bottom edge so the result is one outline.
	signal_expose_event ().connect (
		sigc::mem_fun (*this, &TrackHeader::on_expose_event));

	vbox.set_spacing (0);
	vbox.pack_start (name_button, Gtk::PACK_SHRINK);
	vbox.pack_start (*track_toolbar, Gtk::PACK_SHRINK);
	vbox.show ();
	add (vbox);

	unset_label ();
	set_shadow_type (Gtk::SHADOW_IN);
	set_name ("MixerStripFrame");

	// Follow track name and colour changes. Route names are announced on the
	// route itself, colours on its presentation info.
	track->PropertyChanged.connect (property_connections, invalidator (*this),
	                                sigc::mem_fun (*this, &TrackHeader::property_changed),
	                                gui_context ());
	track->presentation_info ().PropertyChanged.connect (property_connections, invalidator (*this),
	                                                      sigc::mem_fun (*this, &TrackHeader::property_changed),
	                                                      gui_context ());

	show ();
}

TrackHeader::~TrackHeader ()
{
	property_connections.drop_connections ();
	delete track_toolbar;
}

void
TrackHeader::update_name ()
{
	if (!track) {
		return;
	}

	const std::string name = track->name ();
	name_button.set_text (name);
	ArdourWidgets::set_tooltip (name_button, Gtkmm2ext::markup_escape_text (name));
}

void
TrackHeader::update_color ()
{
	if (!track) {
		return;
	}

	const uint32_t color = track->color ();
	name_button.set_fixed_colors (color, color);
}

void
TrackHeader::property_changed (const PBD::PropertyChange& what_changed)
{
	if (what_changed.contains (ARDOUR::Properties::name)) {
		update_name ();
	}
	if (what_changed.contains (ARDOUR::Properties::color)) {
		update_color ();
	}
}

void
TrackHeader::name_button_resized (Gtk::Allocation& alloc)
{
	name_button.set_layout_ellipsize_width (alloc.get_width () * PANGO_SCALE);
}

bool
TrackHeader::on_expose_event (GdkEventExpose* ev)
{
	if (!_selected || !track || !ev) {
		return false;
	}

	const Gtk::Allocation alloc = get_allocation ();
	if (alloc.get_width () <= 2 || alloc.get_height () <= 2) {
		return false;
	}

	// take_copy=true: the temporary RefPtr must own a reference.  Wrapping a
	// borrowed GdkWindow with take_copy=false would unref it on destruction and
	// leave the widget's cached parent window stale.
	Cairo::RefPtr<Cairo::Context> cr =
		Glib::wrap (ev->window, true)->create_cairo_context ();
	if (!cr) {
		return false;
	}

	cr->save ();
	cr->rectangle (ev->area.x, ev->area.y, ev->area.width, ev->area.height);
	cr->clip ();
	cr->rectangle (alloc.get_x (), alloc.get_y (), alloc.get_width (), alloc.get_height ());
	cr->clip ();

	// Remove the frame's bottom border.  Otherwise it would close this part of
	// the contour and leave a horizontal line where the grid continues.
	Gtk::Widget* parent = get_parent ();
	Glib::RefPtr<Gtk::Style> bg_style =
		parent ? parent->get_style () : get_style ();
	const Gdk::Color bg = bg_style->get_bg (Gtk::STATE_NORMAL);
	const int border = std::max (1, get_style ()->get_ythickness ());

	cr->set_source_rgb (bg.get_red_p (), bg.get_green_p (), bg.get_blue_p ());
	cr->rectangle (alloc.get_x (),
	               alloc.get_y () + alloc.get_height () - border,
	               alloc.get_width (), border);
	cr->fill ();

	// Draw the top and side edges in the same colour and width as the grid
	// contour, over the frame's own selected border.
	const Gtkmm2ext::Color contour_color =
		UIConfiguration::instance ().color ("gtk_bright_indicator");
	Gtkmm2ext::set_source_rgba (cr, contour_color);
	cr->set_line_width (2.0);

	const double x = alloc.get_x () + 1.0;
	const double y = alloc.get_y () + 1.0;
	const double w = alloc.get_width () - 2.0;
	const double h = alloc.get_height () - 2.0;

	cr->move_to (x, y);
	cr->line_to (x + w, y);
	cr->move_to (x, y);
	cr->line_to (x, y + h);
	cr->move_to (x + w, y);
	cr->line_to (x + w, y + h);
	cr->stroke ();

	cr->restore ();
	return false;
}

void
TrackHeader::set_selected (bool selected)
{
	if (_selected == selected) {
		return;
	}

	_selected = selected;

	if (_selected) {
		set_shadow_type (Gtk::SHADOW_ETCHED_OUT);
		set_name ("MixerStripSelectedFrame");
	} else {
		set_shadow_type (Gtk::SHADOW_IN);
		set_name ("MixerStripFrame");
	}

	queue_draw ();
}

int
TrackHeader::get_min_width () const
{
	int width = 2*get_border_width () + track_toolbar->get_min_width () + 4;
	return width;
}
