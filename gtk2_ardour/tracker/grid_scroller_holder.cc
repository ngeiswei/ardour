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

#include <algorithm>

#include <ytkmm/scrollbar.h>

#include "grid.h"
#include "grid_scroller_holder.h"

using namespace Tracker;

GridScrollerHolder::GridScrollerHolder (Grid& g, Gtk::ScrolledWindow& s)
	: grid (g)
	, scroller (s)
{
	add (scroller);
	set_size_request (0, -1);
	show ();
}

GridScrollerHolder::~GridScrollerHolder ()
{
}

void
GridScrollerHolder::on_size_request (Gtk::Requisition* req)
{
	// The holder may shrink freely; the actual scroller width is capped in
	// on_size_allocate(). Only its height request matters here.
	Gtk::Requisition scroller_req = scroller.size_request ();
	req->width = 0;
	req->height = scroller_req.height;
}

void
GridScrollerHolder::on_size_allocate (Gtk::Allocation& alloc)
{
	Gtk::Allocation child_alloc = alloc;
	const int desired = desired_width ();

	if (desired > 0 && child_alloc.get_width () > desired) {
		child_alloc.set_width (desired);
	}

	scroller.size_allocate (child_alloc);
}

int
GridScrollerHolder::desired_width () const
{
	int width = 0;

	const std::vector<Gtk::TreeViewColumn*> columns = grid.get_columns ();
	for (Gtk::TreeViewColumn* column : columns) {
		if (column && column->get_visible ()) {
			width += column->get_width ();
		}
	}

	// Reserve the vertical scrollbar's width plus its spacing, so the grid
	// content itself keeps exactly the width of the track-header band and the
	// scrollbar sits at the right of the grid columns.  GtkScrolledWindow
	// subtracts both from the viewport width when the vertical scrollbar is
	// visible; omitting the spacing makes the content 2 px too narrow and the
	// horizontal scrollbar appear even when it is not needed.
	Gtk::VScrollbar* vscrollbar = scroller.get_vscrollbar ();
	if (vscrollbar) {
		width += vscrollbar->size_request ().width;

		int scrollbar_spacing = 0;
		scroller.get_style_property ("scrollbar-spacing", scrollbar_spacing);
		width += scrollbar_spacing;
	}

	return width;
}
