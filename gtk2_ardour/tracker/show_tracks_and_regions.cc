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

#include <glibmm/main.h>

#include "pbd/i18n.h"

#include "gtkmm2ext/gui_thread.h"

#include "ui_config.h"

#include "widgets/tooltips.h"

#include "ardour/midi_track.h"
#include "ardour/playlist.h"
#include "ardour/presentation_info.h"
#include "ardour/region.h"
#include "ardour/route.h"
#include "ardour/session.h"
#include "ardour/session_object.h"
#include "ardour/stripable.h"
#include "ardour/track.h"
#include "ardour/types.h"

#include "show_tracks_and_regions.h"
#include "tracker_editor.h"

using namespace Gtkmm2ext;
using namespace Tracker;

ShowTracksAndRegions::ShowTracksAndRegions (TrackerEditor& te)
	: tracker_editor (te)
	, session (nullptr)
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

	// Let tracker-wide shortcuts work while the visibility tree has focus.
	signal_key_press_event ().connect (
		[this] (GdkEventKey* ev) { return tracker_editor.activate_ardour_binding (ev); });

	ArdourWidgets::set_tooltip (
		tree_view,
		_("Tick a track to show it in the tracker. MIDI region ticks are\n"
		  "independent, so hiding and showing a track keeps its region ticks."));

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
	// Hidden by default; toggled from the Tracker menu or Alt+V.
}

ShowTracksAndRegions::~ShowTracksAndRegions ()
{
	rebuild_connection.disconnect ();
	session_connections.drop_connections ();
	track_connections.drop_connections ();
}

void
ShowTracksAndRegions::set_session (ARDOUR::Session* s)
{
	if (session == s) {
		return;
	}

	rebuild_connection.disconnect ();
	session_connections.drop_connections ();
	track_connections.drop_connections ();
	session = s;

	if (!session) {
		return;
	}

	session->RouteAdded.connect (
		session_connections, invalidator (*this),
		[this] (ARDOUR::RouteList&) { schedule_rebuild (); },
		gui_context ());

	ARDOUR::PresentationInfo::Change.connect (
		session_connections, invalidator (*this),
		[this] (const PBD::PropertyChange& what_changed) {
			if (what_changed.contains (ARDOUR::Properties::order)) {
				schedule_rebuild ();
			}
		},
		gui_context ());
}

void
ShowTracksAndRegions::reset (const TrackRegionsMap& selected_regions_per_track)
{
	rebuild_connection.disconnect ();
	rebuild (false, &selected_regions_per_track);
}

void
ShowTracksAndRegions::rebuild (bool preserve_state, const TrackRegionsMap* reset_selection)
{
	_suppress_changed = true;

	TrackVisibilityMap saved_track_visible;
	RegionVisibilityMap saved_region_visible;
	std::map<PBD::ID, RegionSeq> saved_audio_extents;
	if (preserve_state) {
		collect_state (saved_track_visible, saved_region_visible, saved_audio_extents);
	}

	model->clear ();
	audio_extent_regions.clear ();
	track_connections.drop_connections ();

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
			const PBD::ID track_id = track->id ();

			bool track_visible = false;
			RegionSeq reset_regions;
			const std::map<PBD::ID, bool>* saved_regions = nullptr;

			if (preserve_state) {
				TrackVisibilityMap::const_iterator visible_it = saved_track_visible.find (track_id);
				track_visible = visible_it != saved_track_visible.end () && visible_it->second;

				RegionVisibilityMap::const_iterator regions_it = saved_region_visible.find (track_id);
				if (regions_it != saved_region_visible.end ()) {
					saved_regions = &regions_it->second;
				}
			} else if (reset_selection) {
				TrackRegionsMap::const_iterator selected_it = reset_selection->find (track);
				track_visible = selected_it != reset_selection->end ();
				if (track_visible) {
					reset_regions = selected_it->second;
				}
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
				std::set<RegionPtr, std::owner_less<RegionPtr> > reset_set (
					reset_regions.begin (), reset_regions.end ());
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
					bool region_visible = false;
					if (preserve_state) {
						if (saved_regions) {
							std::map<PBD::ID, bool>::const_iterator region_it =
								saved_regions->find (region->id ());
							region_visible = region_it != saved_regions->end () && region_it->second;
						}
					} else {
						region_visible = reset_set.find (region) != reset_set.end ();
					}

					Gtk::TreeModel::Row child = *(model->append (row.children ()));
					child[columns.visible] = region_visible;
					child[columns.color] = track_color;
					child[columns.name] = region->name ();
					child[columns.track] = track;
					child[columns.region] = region;
				}
			} else if (preserve_state) {
				// Audio regions are not represented in the tracker, but the
				// selected ones still define the visible time range.
				std::map<PBD::ID, RegionSeq>::const_iterator extent_it =
					saved_audio_extents.find (track_id);
				if (extent_it != saved_audio_extents.end ()) {
					audio_extent_regions[track] = extent_it->second;
				}
			} else if (!reset_regions.empty ()) {
				audio_extent_regions[track] = reset_regions;
			}

			connect_track_signals (track);
		}
	}

	tree_view.expand_all ();

	_initialized = true;
	_suppress_changed = false;

	if (preserve_state) {
		changed ();
	}
}

void
ShowTracksAndRegions::rebuild_preserving_state ()
{
	rebuild (true, nullptr);
}

void
ShowTracksAndRegions::schedule_rebuild ()
{
	if (_suppress_changed || !session) {
		return;
	}
	if (rebuild_connection.connected ()) {
		return;
	}
	rebuild_connection = Glib::signal_idle ().connect ([this] () {
		if (structure_changed ()) {
			rebuild_preserving_state ();
		}
		return false;
	});
}

bool
ShowTracksAndRegions::structure_changed () const
{
	if (!session) {
		return false;
	}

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

	Gtk::TreeModel::Children rows = model->children ();
	if (rows.size () != tracks.size ()) {
		return true;
	}

	Gtk::TreeModel::Children::const_iterator row_it = rows.begin ();
	for (auto const& track : tracks) {
		Gtk::TreeModel::Row row = *row_it;
		TrackPtr row_track = row[columns.track];
		if (!row_track || row_track->id () != track->id ()) {
			return true;
		}

		MidiTrackPtr midi_track = std::dynamic_pointer_cast<ARDOUR::MidiTrack> (track);
		if (!midi_track) {
			if (!row.children ().empty ()) {
				return true;
			}
			++row_it;
			continue;
		}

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

		Gtk::TreeModel::Children children = row.children ();
		if (children.size () != regions.size ()) {
			return true;
		}

		Gtk::TreeModel::Children::const_iterator child_it = children.begin ();
		for (auto const& region : regions) {
			RegionPtr child_region = (*child_it)[columns.region];
			if (!child_region || child_region->id () != region->id ()) {
				return true;
			}
			++child_it;
		}

		++row_it;
	}

	return false;
}

void
ShowTracksAndRegions::collect_state (TrackVisibilityMap& track_visible,
                                     RegionVisibilityMap& region_visible,
                                     std::map<PBD::ID, RegionSeq>& audio_extents) const
{
	Gtk::TreeModel::Children rows = model->children ();
	for (Gtk::TreeModel::Children::const_iterator it = rows.begin ();
	     it != rows.end (); ++it) {
		Gtk::TreeModel::Row row = *it;
		TrackPtr track = row[columns.track];
		if (!track) {
			continue;
		}

		const PBD::ID track_id = track->id ();
		track_visible[track_id] = row[columns.visible];
		std::map<PBD::ID, bool>& regions = region_visible[track_id];

		Gtk::TreeModel::Children children = row.children ();
		for (Gtk::TreeModel::Children::const_iterator child_it = children.begin ();
		     child_it != children.end (); ++child_it) {
			Gtk::TreeModel::Row child = *child_it;
			RegionPtr region = child[columns.region];
			if (region) {
				regions[region->id ()] = child[columns.visible];
			}
		}
	}

	for (auto const& extent : audio_extent_regions) {
		if (extent.first) {
			audio_extents[extent.first->id ()] = extent.second;
		}
	}
}

void
ShowTracksAndRegions::connect_track_signals (TrackPtr track)
{
	if (!track) {
		return;
	}

	std::weak_ptr<ARDOUR::Track> weak_track = track;

	// Route names are announced on the route itself.
	track->PropertyChanged.connect (
		track_connections, invalidator (*this),
		[this, weak_track] (const PBD::PropertyChange& what_changed) {
			if (what_changed.contains (ARDOUR::Properties::name)) {
				if (TrackPtr t = weak_track.lock ()) {
					update_track_row (t);
				}
			}
		},
		gui_context ());

	// Colours are announced on the presentation info.
	track->presentation_info ().PropertyChanged.connect (
		track_connections, invalidator (*this),
		[this, weak_track] (const PBD::PropertyChange& what_changed) {
			if (what_changed.contains (ARDOUR::Properties::color)) {
				if (TrackPtr t = weak_track.lock ()) {
					update_track_row (t);
				}
			}
		},
		gui_context ());

	track->DropReferences.connect (
		track_connections, invalidator (*this),
		[this, weak_track] () {
			if (TrackPtr t = weak_track.lock ()) {
				track_dropped (t);
			}
			schedule_rebuild ();
		},
		gui_context ());

	track->PlaylistChanged.connect (
		track_connections, invalidator (*this),
		[this] () { schedule_rebuild (); },
		gui_context ());

	MidiTrackPtr midi_track = std::dynamic_pointer_cast<ARDOUR::MidiTrack> (track);
	if (!midi_track) {
		return;
	}

	std::shared_ptr<ARDOUR::Playlist> playlist = midi_track->playlist ();
	if (!playlist) {
		return;
	}

	playlist->RegionAdded.connect (
		track_connections, invalidator (*this),
		[this] (std::weak_ptr<ARDOUR::Region>) { schedule_rebuild (); },
		gui_context ());

	playlist->RegionRemoved.connect (
		track_connections, invalidator (*this),
		[this] (std::weak_ptr<ARDOUR::Region>) { schedule_rebuild (); },
		gui_context ());

	playlist->ContentsChanged.connect (
		track_connections, invalidator (*this),
		[this] () { schedule_rebuild (); },
		gui_context ());
}

void
ShowTracksAndRegions::update_track_row (TrackPtr track)
{
	if (!track) {
		return;
	}

	const PBD::ID track_id = track->id ();
	const std::string track_color =
		TrackerUtils::color_to_string (track->color ());

	Gtk::TreeModel::Children rows = model->children ();
	for (Gtk::TreeModel::Children::const_iterator it = rows.begin ();
	     it != rows.end (); ++it) {
		Gtk::TreeModel::Row row = *it;
		TrackPtr row_track = row[columns.track];
		if (!row_track || row_track->id () != track_id) {
			continue;
		}

		row[columns.name] = track->name ();
		row[columns.color] = track_color;

		Gtk::TreeModel::Children children = row.children ();
		for (Gtk::TreeModel::Children::const_iterator child_it = children.begin ();
		     child_it != children.end (); ++child_it) {
			(*child_it)[columns.color] = track_color;
		}
		return;
	}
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
