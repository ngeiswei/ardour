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

#ifndef __ardour_tracker_grid_cursor_h_
#define __ardour_tracker_grid_cursor_h_

#include <ytkmm/celleditable.h>
#include <ytkmm/treeiter.h>
#include <ytkmm/treeviewcolumn.h>

#include <temporal/beats.h>

#include "tracker_column.h"
#include "tracker_indices.h"

namespace Tracker {

class TrackPattern;

/**
 * The cursor position, in every coordinate system the grid uses.
 *
 * The cursor is simultaneously a row in the model, a cell in the tree
 * view and a (mti, mri, cgi) address in the pattern; the redundant
 * fields are kept in sync by Grid's set_current_{row,col,cursor}()
 * methods, which remain the only sanctioned way to move it.
 */
struct GridCursor
{
	// Location associated with the current cursor
	Temporal::Beats         beats;
	Gtk::TreeModel::Path    path = Gtk::TreeModel::Path (1);
	RowIdx                  row_idx = RowIdx (-1); // BasePattern::INVALID_ROW
	Gtk::TreeModel::Row     row;
	ColIdx                  col_idx = ColIdx (0);
	Gtk::TreeViewColumn*    column = nullptr;
	MtiIdx                  mti = MtiIdx (-1); // midi track index
	MriIdx                  mri = MriIdx (-1); // midi region index
	CgiIdx                  cgi = CgiIdx (-1); // column group index (INVALID_CGI)
	ColIdx                  pos = ColIdx (0);  // toolbar position, once adjusted

	// Note/automation cell type under the cursor; NOTE_SEPARATOR /
	// AUTOMATION_SEPARATOR mean the cursor sits on an inactive cell.
	TrackerColumn::NoteType       note_type = TrackerColumn::NoteType::NOTE;
	TrackerColumn::AutomationType automation_type = TrackerColumn::AutomationType::AUTOMATION_SEPARATOR;
	bool                          is_note_type = true;

	// Track patterns around the cursor (previous = the one the cursor is
	// leaving, current = the one it is on), cached for cursor moves.
	TrackPattern* previous_tp = nullptr;
	TrackPattern* current_tp = nullptr;
};

/**
 * State of an in-progress inline cell edit (this is *not* related to
 * step edit mode): which cell is being edited and with which editable
 * widget.
 */
struct GridEditing
{
	Gtk::TreeModel::Path path;
	RowIdx               row_idx = RowIdx (-1); // BasePattern::INVALID_ROW
	ColIdx               col = ColIdx (-1);     // BasePattern::INVALID_COL
	MtiIdx               mti = MtiIdx (-1);
	MriIdx               mri = MriIdx (-1);
	CgiIdx               cgi = CgiIdx (-1);     // BasePattern::INVALID_CGI
	TrackPattern*        mtp = nullptr;
	Gtk::CellEditable*   editable = nullptr;
};

} // ~namespace Tracker

#endif /* __ardour_tracker_grid_cursor_h_ */
