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

#ifndef __ardour_tracker_grid_model_h_
#define __ardour_tracker_grid_model_h_

#include <vector>

#include <ytkmm/treemodel.h>
#include <ytkmm/treemodelcolumn.h>
#include <pangomm/attrlist.h>
#include <pangomm/layout.h>

#include <ydkmm/color.h>

namespace Tracker {

/**
 * The Grid's Gtk::ListStore schema.
 *
 * One row per row of the global row space, with, per track (mti) and per
 * column group (cgi), a text column plus background/foreground color
 * (and, where relevant, Pango attributes/alignment) columns.  The
 * containers are indexed directly by [mti][cgi]; see ensure_tracks().
 *
 * Note: this used to be a struct nested in Grid.  It is now standalone:
 * it is pure data (a ColumnRecord), knows nothing about the tree view,
 * and is the natural seed of a full schema/lookup-table class should the
 * Grid decomposition proceed further.
 */
struct GridModelColumns : public Gtk::TreeModel::ColumnRecord
{
	GridModelColumns ();

	// Resize the internal vectors so that indexing by [mti][cgi]
	// is safe for the given dimensions.
	void ensure_tracks (size_t ntracks, size_t nnotes, size_t nauto);

	// Register all model columns with the ColumnRecord for the
	// given dimensions.  Must be called after ensure_tracks().
	void add_all_columns (size_t ntracks, size_t nnotes, size_t nauto);

	// Initialize every color column of a freshly created row to the
	// given defaults.  Color columns are always applied to their
	// renderer (via the *-gdk attributes), so a cell whose color is
	// never (re)written by a redisplay must still hold a sane value.
	void init_colors (Gtk::TreeModel::Row& row,
	                  const Gdk::Color& background,
	                  const Gdk::Color& foreground) const;

	// TODO: add empty columns to separate between each note track and each automations
	Gtk::TreeModelColumn<Gdk::Color> _background_color;
	Gtk::TreeModelColumn<Gdk::Color> _time_background_color;
	// TODO: maybe use a row_idx column to rapidely retrieve the row_idx of a row
	Gtk::TreeModelColumn<std::string> time;
	std::vector<Gtk::TreeModelColumn<Gdk::Color> > _left_right_separator_background_color;
	std::vector<Gtk::TreeModelColumn<std::string> > left_separator;
	std::vector<Gtk::TreeModelColumn<std::string> > region_name;
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > note_name;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _note_background_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _note_foreground_color;
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > channel;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _channel_background_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _channel_foreground_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Pango::AttrList> > > _channel_attributes;
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > velocity;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _velocity_background_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _velocity_foreground_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Pango::AttrList> > > _velocity_attributes;
	std::vector<std::vector<Gtk::TreeModelColumn<Pango::Alignment> > > _velocity_alignment;
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > delay;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _delay_background_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _delay_foreground_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Pango::AttrList> > > _delay_attributes;
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > _note_empty; // empty column used as separator
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > automation;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _automation_background_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _automation_foreground_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Pango::AttrList> > > _automation_attributes;
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > automation_delay;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _automation_delay_background_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > > _automation_delay_foreground_color;
	std::vector<std::vector<Gtk::TreeModelColumn<Pango::AttrList> > > _automation_delay_attributes;
	std::vector<std::vector<Gtk::TreeModelColumn<std::string> > > _automation_empty; // empty column used as separator
	std::vector<Gtk::TreeModelColumn<std::string> > right_separator;
	std::vector<Gtk::TreeModelColumn<std::string> > track_separator;
};

} // ~namespace Tracker

#endif /* __ardour_tracker_grid_model_h_ */
