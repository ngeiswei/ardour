/*
 * Copyright (C) 2024 Nil Geisweiller <ngeiswei@gmail.com>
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

#ifndef __ardour_tracker_tracker_indices_h_
#define __ardour_tracker_tracker_indices_h_

namespace Tracker {

/**
 * Strongly typed coordinate index for the tracker model and grid.
 *
 * The tracker addresses its data with a handful of distinct indices: row
 * (RowIdx), track (MtiIdx), midi region (MriIdx), column group (CgiIdx)
 * and physical tree column (ColIdx).  They are all ints under the hood,
 * and passing the wrong one for another (mti where mri is expected) is a
 * classic silent bug of this code base.  Deriving each from a distinct
 * tag type makes such mix-ups a compile error:
 *
 *  - Construction from an int and conversion back to int are implicit,
 *    so plain arithmetic, comparisons with literals (including the
 *    INVALID_* sentinels) and interop with Ardour's int-based APIs keep
 *    working unchanged.
 *  - Construction from and assignment from a *different* TrackerIdx kind
 *    is deleted, so a RowIdx can never become an MtiIdx except through
 *    an explicit int round trip.
 */
template<typename Tag>
class TrackerIdx
{
public:
	constexpr TrackerIdx (int v = -1) : _v (v) {}

	template<typename OtherTag>
	TrackerIdx (const TrackerIdx<OtherTag>&) = delete;

	template<typename OtherTag>
	TrackerIdx& operator= (const TrackerIdx<OtherTag>&) = delete;

	constexpr operator int () const { return _v; }

	TrackerIdx& operator++ () { ++_v; return *this; }
	TrackerIdx operator++ (int) { TrackerIdx t (*this); ++_v; return t; }
	TrackerIdx& operator-- () { --_v; return *this; }
	TrackerIdx operator-- (int) { TrackerIdx t (*this); --_v; return t; }
	TrackerIdx& operator+= (int o) { _v += o; return *this; }
	TrackerIdx& operator-= (int o) { _v -= o; return *this; }

private:
	int _v;
};

struct RowIdxTag {};
struct MtiIdxTag {};
struct MriIdxTag {};
struct CgiIdxTag {};
struct ColIdxTag {};

// Row of the global row space (or of a pattern, depending on the function
// documented to take it).
typedef TrackerIdx<RowIdxTag> RowIdx;
// Index of a track (as in mti: midi track index).
typedef TrackerIdx<MtiIdxTag> MtiIdx;
// Index of a midi region within a track (as in mri).
typedef TrackerIdx<MriIdxTag> MriIdx;
// Index of a column group, i.e. of a note column or an automation column
// within a track (as in cgi).
typedef TrackerIdx<CgiIdxTag> CgiIdx;
// Index of a physical column of the grid's tree view.
typedef TrackerIdx<ColIdxTag> ColIdx;

// Typed counterpart of BasePattern::INVALID_ROW, convenient in expressions
// mixing an index with the invalid value (ternaries, defaults...).
inline constexpr RowIdx invalid_row (-1);

} // ~namespace Tracker

#endif /* __ardour_tracker_tracker_indices_h_ */
