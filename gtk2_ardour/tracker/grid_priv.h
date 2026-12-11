/*
 *   Copyright (C) 2010-2024 by Nil Geisweiller
 *
 *   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; either version 2 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the Free Software
 *   Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#ifndef _TRACKER_GRID_PRIV_H
#define _TRACKER_GRID_PRIV_H

#include <string>

#include <ydkmm/color.h>
#include <ytkmm/treemodel.h>
#include <ytkmm/treemodelcolumn.h>

#include "gtkmm2ext/colors.h"

namespace Tracker {

// True while a full redisplay is in progress: every cell is going to be
// written anyway, so set_cell can skip the compare-before-write.
inline bool paint_full = false;

// A GtkTreeModel write is expensive: it emits row-changed and makes the
// view re-examine (and typically redraw) the row.  A redisplay rewrites
// far more cells than it actually changes - a full one rewrites all of
// them - so compare first and skip the write when nothing moved.
inline void
set_cell (Gtk::TreeModel::Row& row, const Gtk::TreeModelColumn<std::string>& col, const std::string& value)
{
	if (paint_full || row.get_value (col) != value) {
		row.set_value (col, value);
	}
}

inline void
set_cell (Gtk::TreeModel::Row& row, const Gtk::TreeModelColumn<std::string>& col, const char* value)
{
	set_cell (row, col, std::string (value));
}

inline void
set_cell (Gtk::TreeModel::Row& row, const Gtk::TreeModelColumn<Gdk::Color>& col, const Gdk::Color& value)
{
	if (paint_full || row.get_value (col) != value) {
		row.set_value (col, value);
	}
}

// Convert a packed RRGGBBAA color (the format used by the UI
// configuration) into the Gdk representation used natively by the
// model's color columns.
inline Gdk::Color
gdk_color (Gtkmm2ext::Color c)
{
	Gdk::Color color;
	color.set_rgb (((c >> 24) & 0xff) * 0x101,
	               ((c >> 16) & 0xff) * 0x101,
	               ((c >>  8) & 0xff) * 0x101);
	return color;
}

} // namespace Tracker

#endif // _TRACKER_GRID_PRIV_H
