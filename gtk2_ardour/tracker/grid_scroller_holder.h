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

#ifndef __ardour_tracker_grid_scroller_holder_h_
#define __ardour_tracker_grid_scroller_holder_h_

#include <ytkmm/bin.h>
#include <ytkmm/scrolledwindow.h>

namespace Tracker {

class Grid;

/**
 * Container that gives the grid scroller at most its content width, while
 * still allowing it to shrink with the window and show a horizontal scrollbar.
 *
 * The scroller itself cannot express "shrink to content width but expand no
 * further" in GTK2, so this holder reports a minimum width of zero and caps
 * the child allocation at the sum of the visible grid columns.
 */
class GridScrollerHolder : public Gtk::Bin
{
public:
	GridScrollerHolder (Grid& grid, Gtk::ScrolledWindow& scroller);
	~GridScrollerHolder ();

protected:
	void on_size_request (Gtk::Requisition* req) override;
	void on_size_allocate (Gtk::Allocation& alloc) override;

private:
	int desired_width () const;

	Grid& grid;
	Gtk::ScrolledWindow& scroller;
};

} // ~namespace Tracker

#endif /* __ardour_tracker_grid_scroller_holder_h_ */
