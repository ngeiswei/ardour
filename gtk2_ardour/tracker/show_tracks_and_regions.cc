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
#include <cmath>
#include <set>
#include <vector>

#include "pbd/i18n.h"

#include "ui_config.h"

#include "ardour/midi_track.h"
#include "ardour/playlist.h"
#include "ardour/region.h"
#include "ardour/route.h"
#include "ardour/session.h"
#include "ardour/stripable.h"
#include "ardour/track.h"
#include "ardour/types.h"

#include "show_tracks_and_regions.h"

using namespace Tracker;

ShowTracksAndRegions::ShowTracksAndRegions (TrackerEditor&)
	: session (nullptr)
	, _initialized (false)
	, _suppress_changed (false)
{
	set_shadow_type (Gtk::SHADOW_IN);

	model = Gtk::TreeStore::create (columns);
	tree_view.set_model (model);
	tree_view.set_headers_visible (true);
	tree_view.get_selection ()->set_mode (Gtk::SELECTION_NONE);
	tree_view.set_enable_search (false);
	tree_view.set_reorderable (false);
	tree_view.set_rules_hint (true);
	tree_view.set_name ("EditGroupList");

	const int show_column_width = std::max (
		40, (int) rint (40 * UIConfiguration::instance ().get_ui_scale ()));

	Gtk::TreeViewColumn* visible_column =
		Gtk::manage (new Gtk::TreeViewColumn (_("Show"), columns.visible));
	visible_column->set_sizing (Gtk::TREE_VIEW_COLUMN_FIXED);
	visible_column->set_fixed_width (show_column_width);
	visible_column->set_expand (false);
	visible_column->set_alignment (Gtk::ALIGN_CENTER);

	Gtk::CellRendererToggle* toggle_renderer =
		dynamic_cast<Gtk::CellRendererToggle*> (visible_column->get_first_cell ());
	if (toggle_renderer) {
		toggle_renderer->property_activatable () = true;
		toggle_renderer->property_radio () = false;
		toggle_renderer->signal_toggled ().connect (
			sigc::mem_fun (*this, &ShowTracksAndRegions::on_visible_toggled));
	}
	tree_view.append_column (*visible_column);

	Gtk::TreeViewColumn* color_column = Gtk::manage (new Gtk::TreeViewColumn (""));
	Gtk::CellRendererText* color_renderer = Gtk::manage (new Gtk::CellRendererText ());
	color_renderer->property_text () = " ";
	color_renderer->property_xpad () = 0;
	color_renderer->property_ypad () = 0;
	color_column->pack_start (*color_renderer, true);
	color_column->add_attribute (color_renderer->property_cell_background (), columns.color);
	color_column->set_sizing (Gtk::TREE_VIEW_COLUMN_FIXED);
	color_column->set_fixed_width (std::max (
		5, (int) rint (5 * UIConfiguration::instance ().get_ui_scale ())));
	color_column->set_expand (false);

	Gtk::TreeViewColumn* name_column =
		Gtk::manage (new Gtk::TreeViewColumn (_("Track / Region"), columns.name));
	name_column->set_sizing (Gtk::TREE_VIEW_COLUMN_FIXED);
	name_column->set_expand (true);

	Gtk::CellRendererText* name_renderer =
		dynamic_cast<Gtk::CellRendererText*> (name_column->get_first_cell ());
	if (name_renderer) {
		name_renderer->property_ellipsize () = Pango::ELLIPSIZE_END;
	}
	tree_view.append_column (*name_column);

	// Keep the expander arrow in the name column rather than in the visibility
	// checkbox column.
	tree_view.set_expander_column (*name_column);

	// Colour swatch: fixed-width cue at the far right of the tree.
	tree_view.append_column (*color_column);

	scroller.add (tree_view);
	scroller.set_policy (Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
	scroller.set_shadow_type (Gtk::SHADOW_NONE);
	scroller.show ();
	tree_view.show ();
	add (scroller);

	set_size_request (
		std::max (120, (int) rint (120 * UIConfiguration::instance ().get_ui_scale ())),
		-1);
	show ();
}

ShowTracksAndRegions::~ShowTracksAndRegions ()
{
}

void
ShowTracksAndRegions::set_session (ARDOUR::Session* s)
{
	session = s;
}

void
ShowTracksAndRegions::reset (const TrackRegionsMap& selected_regions_per_track)
{
	_suppress_changed = true;

	model->clear ();
	audio_extent_regions.clear ();

	if (session) {
		std::shared_ptr<ARDOUR::RouteList> routes = session->get_tracks ();
		std::vector<TrackPtr> tracks;

		if (routes) {
			for (auto const& route : *routes) {
				TrackPtr track = std::dynamic_pointer_cast<ARDOUR::Track> (route);
				if (track) {
					tracks.push_back (track);
				}
			}
		}

		std::sort (tracks.begin (), tracks.end (), ARDOUR::Stripable::Sorter ());

		for (auto const& track : tracks) {
			TrackRegionsMap::const_iterator selected_it =
				selected_regions_per_track.find (track);
			const bool track_visible = selected_it != selected_regions_per_track.end ();

			RegionSeq selected_regions;
			if (track_visible) {
				selected_regions = selected_it->second;
			}

			const std::string track_color =
				TrackerUtils::color_to_string (track->color ());

			Gtk::TreeModel::Row row = *(model->append ());
			row[columns.visible] = track_visible;
			row[columns.color] = track_color;
			row[columns.name] = track->name ();
			row[columns.track] = track;
			row[columns.region] = RegionPtr ();

			MidiTrackPtr midi_track = std::dynamic_pointer_cast<ARDOUR::MidiTrack> (track);
			if (midi_track) {
				std::set<RegionPtr, std::owner_less<RegionPtr> > selected_set (
					selected_regions.begin (), selected_regions.end ());
				std::vector<RegionPtr> regions;

				std::shared_ptr<ARDOUR::Playlist> playlist = midi_track->playlist ();
				if (playlist) {
					std::shared_ptr<ARDOUR::RegionList> region_list = playlist->region_list ();
					if (region_list) {
						for (auto const& region : *region_list) {
							regions.push_back (region);
						}
					}
				}

				std::stable_sort (regions.begin (), regions.end (),
				                  [] (const RegionPtr& a, const RegionPtr& b) {
					                  if (a->position () != b->position ()) {
						                  return a->position () < b->position ();
					                  }
					                  return a->layer () < b->layer ();
				                  });

				for (auto const& region : regions) {
					Gtk::TreeModel::Row child = *(model->append (row.children ()));
					child[columns.visible] = selected_set.find (region) != selected_set.end ();
					child[columns.color] = track_color;
					child[columns.name] = region->name ();
					child[columns.track] = track;
					child[columns.region] = region;
				}
			} else if (!selected_regions.empty ()) {
				// Audio regions are not represented in the tracker, but the
				// selected ones still define the visible time range.
				audio_extent_regions[track] = selected_regions;
			}
		}
	}

	tree_view.expand_all ();

	_initialized = true;
	_suppress_changed = false;
}

TrackRegionsMap
ShowTracksAndRegions::build_regions_per_track () const
{
	TrackRegionsMap regions_per_track;

	if (!model) {
		return regions_per_track;
	}

	Gtk::TreeModel::Children rows = model->children ();
	for (Gtk::TreeModel::Children::const_iterator it = rows.begin ();
	     it != rows.end (); ++it) {
		Gtk::TreeModel::Row row = *it;
		if (!row[columns.visible]) {
			continue;
		}

		TrackPtr track = row[columns.track];
		if (!track) {
			continue;
		}

		RegionSeq regions;
		Gtk::TreeModel::Children children = row.children ();
		for (Gtk::TreeModel::Children::const_iterator child_it = children.begin ();
		     child_it != children.end (); ++child_it) {
			Gtk::TreeModel::Row child = *child_it;
			if (child[columns.visible]) {
				RegionPtr region = child[columns.region];
				if (region) {
					regions.push_back (region);
				}
			}
		}

		std::map<TrackPtr, RegionSeq, std::owner_less<TrackPtr> >::const_iterator audio_it =
			audio_extent_regions.find (track);
		if (audio_it != audio_extent_regions.end () && regions.empty ()) {
			regions = audio_it->second;
		}

		regions_per_track[track] = regions;
	}

	return regions_per_track;
}

void
ShowTracksAndRegions::on_visible_toggled (const std::string& path)
{
	if (_suppress_changed) {
		return;
	}

	Gtk::TreeModel::iterator iter = model->get_iter (Gtk::TreeModel::Path (path));
	if (!iter) {
		return;
	}

	Gtk::TreeModel::Row row = *iter;
	row[columns.visible] = !row[columns.visible];

	changed ();
}
