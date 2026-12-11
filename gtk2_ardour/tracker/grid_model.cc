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

#include "grid_model.h"

using namespace Gtk;

namespace {
	template <class T>
	std::vector<T>&
	ensure_size (std::vector<T>& vec, size_t size)
	{
		// Resize (not just grow): the lookup-table vectors used by the Grid
		// persist across schema rebuilds, so they must shrink back down when
		// the note/automation capacity decreases.  Otherwise stale column
		// indices from the previous (larger) schema survive and cause
		// out-of-range lookups in redisplay_visible_*().
		vec.resize (size);
		return vec;
	}

	template <class T>
	std::vector<std::vector<T> >&
	ensure_size_2d (std::vector<std::vector<T> >& vec, size_t dim1, size_t dim2)
	{
		ensure_size (vec, dim1);
		for (size_t i = 0; i < dim1; i++) {
			ensure_size (vec[i], dim2);
		}
		return vec;
	}
}

namespace Tracker {

GridModelColumns::GridModelColumns ()
{
	add (_background_color);
	add (_time_background_color);
	add (time);
}

void
GridModelColumns::ensure_tracks (size_t ntracks, size_t nnotes, size_t nauto)
{
	ensure_size (_left_right_separator_background_color, ntracks);
	ensure_size (left_separator, ntracks);
	ensure_size (region_name, ntracks);

	ensure_size_2d (note_name, ntracks, nnotes);
	ensure_size_2d (_note_background_color, ntracks, nnotes);
	ensure_size_2d (_note_foreground_color, ntracks, nnotes);
	ensure_size_2d (channel, ntracks, nnotes);
	ensure_size_2d (_channel_background_color, ntracks, nnotes);
	ensure_size_2d (_channel_foreground_color, ntracks, nnotes);
	ensure_size_2d (_channel_attributes, ntracks, nnotes);
	ensure_size_2d (velocity, ntracks, nnotes);
	ensure_size_2d (_velocity_background_color, ntracks, nnotes);
	ensure_size_2d (_velocity_foreground_color, ntracks, nnotes);
	ensure_size_2d (_velocity_attributes, ntracks, nnotes);
	ensure_size_2d (_velocity_alignment, ntracks, nnotes);
	ensure_size_2d (delay, ntracks, nnotes);
	ensure_size_2d (_delay_background_color, ntracks, nnotes);
	ensure_size_2d (_delay_foreground_color, ntracks, nnotes);
	ensure_size_2d (_delay_attributes, ntracks, nnotes);
	ensure_size_2d (_note_empty, ntracks, nnotes);

	ensure_size_2d (automation, ntracks, nauto);
	ensure_size_2d (_automation_background_color, ntracks, nauto);
	ensure_size_2d (_automation_foreground_color, ntracks, nauto);
	ensure_size_2d (_automation_attributes, ntracks, nauto);
	ensure_size_2d (automation_delay, ntracks, nauto);
	ensure_size_2d (_automation_delay_background_color, ntracks, nauto);
	ensure_size_2d (_automation_delay_foreground_color, ntracks, nauto);
	ensure_size_2d (_automation_delay_attributes, ntracks, nauto);
	ensure_size_2d (_automation_empty, ntracks, nauto);

	ensure_size (right_separator, ntracks);
	ensure_size (track_separator, ntracks);
}

void
GridModelColumns::add_all_columns (size_t ntracks, size_t nnotes, size_t nauto)
{
	// The three global columns (_background_color, _time_background_color
	// and time) are already registered by the GridModelColumns constructor,
	// so only the per-track columns are registered here.

	for (size_t mti = 0; mti < ntracks; mti++) {
		add (_left_right_separator_background_color[mti]);
		add (left_separator[mti]);
		add (region_name[mti]);

		for (size_t cgi = 0; cgi < nnotes; cgi++) {
			add (note_name[mti][cgi]);
			add (_note_background_color[mti][cgi]);
			add (_note_foreground_color[mti][cgi]);
			add (channel[mti][cgi]);
			add (_channel_background_color[mti][cgi]);
			add (_channel_foreground_color[mti][cgi]);
			add (_channel_attributes[mti][cgi]);
			add (velocity[mti][cgi]);
			add (_velocity_background_color[mti][cgi]);
			add (_velocity_foreground_color[mti][cgi]);
			add (_velocity_attributes[mti][cgi]);
			add (_velocity_alignment[mti][cgi]);
			add (delay[mti][cgi]);
			add (_delay_background_color[mti][cgi]);
			add (_delay_foreground_color[mti][cgi]);
			add (_delay_attributes[mti][cgi]);
			add (_note_empty[mti][cgi]);
		}

		for (size_t cgi = 0; cgi < nauto; cgi++) {
			add (automation[mti][cgi]);
			add (_automation_background_color[mti][cgi]);
			add (_automation_foreground_color[mti][cgi]);
			add (_automation_attributes[mti][cgi]);
			add (automation_delay[mti][cgi]);
			add (_automation_delay_background_color[mti][cgi]);
			add (_automation_delay_foreground_color[mti][cgi]);
			add (_automation_delay_attributes[mti][cgi]);
			add (_automation_empty[mti][cgi]);
		}

		add (right_separator[mti]);
		add (track_separator[mti]);
	}
}

void
GridModelColumns::init_colors (Gtk::TreeModel::Row& row,
                               const Gdk::Color& background,
                               const Gdk::Color& foreground) const
{
	row[_background_color] = background;
	row[_time_background_color] = background;

	for (const auto& col : _left_right_separator_background_color) {
		row[col] = background;
	}

	const auto init_2d = [&row] (const std::vector<std::vector<Gtk::TreeModelColumn<Gdk::Color> > >& cols,
	                              const Gdk::Color& color) {
		for (const auto& per_mti : cols) {
			for (const auto& col : per_mti) {
				row[col] = color;
			}
		}
	};

	init_2d (_note_background_color, background);
	init_2d (_note_foreground_color, foreground);
	init_2d (_channel_background_color, background);
	init_2d (_channel_foreground_color, foreground);
	init_2d (_velocity_background_color, background);
	init_2d (_velocity_foreground_color, foreground);
	init_2d (_delay_background_color, background);
	init_2d (_delay_foreground_color, foreground);
	init_2d (_automation_background_color, background);
	init_2d (_automation_foreground_color, foreground);
	init_2d (_automation_delay_background_color, background);
	init_2d (_automation_delay_foreground_color, foreground);
}

} // ~namespace Tracker
