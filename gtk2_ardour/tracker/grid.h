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

#ifndef __ardour_tracker_tracker_grid_h_
#define __ardour_tracker_tracker_grid_h_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <sigc++/connection.h>

#include <boost/bimap/bimap.hpp>

#include <ydkmm/color.h>
#include <ytkmm/liststore.h>
#include <ytkmm/treeview.h>
#include <ytkmm/tooltip.h>

#include "ardour/midi_state_tracker.h"

#include "../piano_key_bindings.h"

#include "main_toolbar.h"
#include "midi_region_pattern.h"
#include "pattern.h"
#include "track_automation_pattern.h"
#include "tracker_column.h"
#include "tracker_utils.h"
#include "column_content_type.h"
#include "subgrid_selector.h"

namespace Gtk {
class CheckMenuItem;
}

namespace Tracker {

// The number of columns is no longer hard-limited.  Columns are allocated
// on demand.
#define LEFT_RIGHT_SEPARATOR_WIDTH 16
#define GROUP_SEPARATOR_WIDTH 8
#define TRACK_SEPARATOR_WIDTH 8

// Number digits required to represent delay. 5 char because delay requires 4
// digit + 1 char for - sign.
#define HEX_DELAY_DIGITS 4
#define DEC_DELAY_DIGITS 5

class TrackerEditor;

class Grid : public Gtk::TreeView
{
public:
	explicit Grid (TrackerEditor& te);
	~Grid ();

	struct GridModelColumns : public Gtk::TreeModel::ColumnRecord {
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

	// For playhead synchronization
	sigc::connection clock_connection;
	void connect_clock ();
	void disconnect_clock ();

	// Set column header title and tooltip
	void set_col_title (Gtk::TreeViewColumn* col, const std::string& title, const std::string& tooltip);

	// Assign an automation parameter to a column and return the corresponding
	// column index
	ColIdx select_available_automation_column (MtiIdx mti /* midi track index */);
	ColIdx add_main_automation_column (MtiIdx mti, const Evoral::Parameter& param);
	ColIdx add_midi_automation_column (MtiIdx mti, const Evoral::Parameter& param);
	ColIdx add_processor_automation_column (MtiIdx mti, ProcessorPtr processor,
	                                     const Evoral::Parameter& what);

	void change_all_channel_tracks_visibility (MtiIdx mti, bool yn, const Evoral::Parameter& param);
	void update_automation_column_visibility (MtiIdx mti, const IDParameter& id_param);

	// Return if the automation column associated to this parameter is currently visible
	bool is_automation_visible (MtiIdx mti, const IDParameter& id_param) const;

	void set_automation_column_visible (MtiIdx mti, const IDParameter& id_param, ColIdx column, bool showit);

	// Return true iff there exists some automation in that mti that is visible
	bool has_visible_automation (MtiIdx mti) const;

	// Return true if the given column is currently visible
	bool is_main_column_visible (ColIdx column) const;

	// Return true if the gain column is visible
	bool is_gain_visible (MtiIdx mti) const;
	bool is_trim_visible (MtiIdx mti) const;
	bool is_mute_visible (MtiIdx mti) const;
	bool is_pan_visible (MtiIdx mti) const;
	void update_gain_column_visibility (MtiIdx mti);
	void update_trim_column_visibility (MtiIdx mti);
	void update_mute_column_visibility (MtiIdx mti);
	void update_pan_columns_visibility (MtiIdx mti);

private:
	// Shared implementation of update_{gain,trim,mute}_column_visibility:
	// allocate a column for param if needed, then set its visibility from
	// the menu item state and redisplay.  The column store is passed (rather
	// than one of its elements by reference) because add_main_automation_column
	// may rebuild the schema, which clears and refills these vectors.
	void update_main_automation_column_visibility (MtiIdx mti, Gtk::CheckMenuItem* item, std::vector<int>& columns, const Evoral::Parameter& param);

public:

	////////////////////////
	// Display Pattern    //
	////////////////////////

	void redisplay_visible_note ();
	void redisplay_visible_left_separator (MtiIdx mti) const;
	ColIdx note_colnum (MtiIdx mti, CgiIdx cgi /* column group index */) const;
	void redisplay_visible_channel ();
	ColIdx note_channel_colnum (MtiIdx mti, CgiIdx cgi) const;
	void redisplay_visible_velocity ();
	ColIdx note_velocity_colnum (MtiIdx mti, CgiIdx cgi) const;
	void redisplay_visible_delay ();
	ColIdx note_delay_colnum (MtiIdx mti, CgiIdx cgi) const;
	void redisplay_visible_note_separator ();
	ColIdx note_separator_colnum (MtiIdx mti, CgiIdx cgi) const;
	void redisplay_visible_automation ();
	ColIdx automation_colnum (MtiIdx mti, CgiIdx cgi) const;
	void redisplay_visible_automation_delay ();
	ColIdx automation_delay_colnum (MtiIdx mti, CgiIdx cgi) const;
	void redisplay_visible_automation_separator ();
	ColIdx automation_separator_colnum (MtiIdx mti, CgiIdx cgi) const;
	void redisplay_visible_right_separator (MtiIdx mti) const;

	int base () const;
	bool is_hex () const;
	int precision () const;

	// Return the column of the first defined and editable cell of the current
	// row
	Gtk::TreeViewColumn* first_defined_col ();

	void setup ();
	void read_keyboard_layout ();     // Read keyboard layout from config
	void read_colors ();              // Read colors from config
	void redisplay_global_columns (); // time, color, font

	// Note: Gtk::TreeModel::Row is TreeRow defined in treeiter.h in gtkmm.
	void reset_off_on_note (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);

	// Set pattern rows_per_beat
	void set_rows_per_beat (uint16_t rpb, bool refresh=false);

	/** Audition the row under the cursor.
	 *
	 * Play every note that is displayed on the current row (in all visible
	 * note columns), respecting each note's offset within the row, and
	 * release each one at its own end or at the end of the row, whichever
	 * comes first.  In other words the row is played as it would sound
	 * during playback, then cut off when the row is over.
	 */
	void preview_row ();

	void redisplay_grid ();
	void redisplay_grid_direct_call ();
	void redisplay_grid_connect_call ();
	void redisplay_left_right_separator_columns ();
	void redisplay_left_right_separator_columns (MtiIdx mti, bool force = true);
	void redisplay_left_right_separator_columns (TrackPtr track);
	void set_right_separator_width (MtiIdx mti, int width);
	void redisplay_track_separator (MtiIdx mti);
	void redisplay_track_separator_columns ();
	void redisplay_undefined_notes (Gtk::TreeModel::Row& row, MtiIdx mti); // Display undefined notes at row and mti
	void redisplay_undefined_note (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi); // Display undefined note at row, mti and cgi
	void redisplay_undefined_automations (Gtk::TreeModel::Row& row, MtiIdx mti, const ParameterSet& enabled_params);
	void redisplay_undefined_automation (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);
	void redisplay_note_background (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);
	void redisplay_current_note_cursor (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);
	void redisplay_blank_note_foreground (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);
	void redisplay_automation_background (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);
	void redisplay_note_foreground (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi);
	void redisplay_current_automation_cursor (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);
	void redisplay_current_cursor ();
	void redisplay_current_row_background ();
	void redisplay_blank_automation_foreground (Gtk::TreeModel::Row& row, MtiIdx mti, CgiIdx cgi);
	void redisplay_automation (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const IDParameter& id_param);
	void redisplay_automation_interpolation (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const IDParameter& id_param);
	void redisplay_cell_background (RowIdx row_idx, ColIdx col_idx);
	void redisplay_row_background (Gtk::TreeModel::Row& row, RowIdx row_idx);
	void redisplay_row_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, const Gdk::Color& color);
	void redisplay_row_mti_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, const Gdk::Color& color);
	void redisplay_row_mti_notes_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, const Gdk::Color& color);
	void redisplay_row_mti_automations_background_color (Gtk::TreeModel::Row& row, RowIdx row_idx, MtiIdx mti, const IDParameterSet& id_params, const Gdk::Color& color);
	void redisplay_current_row ();
	void redisplay_pattern ();
	void redisplay_track (MtiIdx mti, const TrackPatternPhenomenalDiff* tp_diff = 0);
	void redisplay_inter_midi_regions (MtiIdx mti);
	void redisplay_midi_track (MtiIdx mti, const MidiTrackPattern& mtp, const MidiTrackPatternPhenomenalDiff* mtp_diff = 0);
	void redisplay_track_all_automations (MtiIdx mti, const TrackAllAutomationsPattern& taap, const TrackAllAutomationsPatternPhenomenalDiff* taap_diff = 0);
	void redisplay_main_automations (MtiIdx mti, const MainAutomationPattern& map, const AutomationPatternPhenomenalDiff* map_diff = 0);
	void redisplay_processor_automations (MtiIdx mti, const ProcessorAutomationPattern& pap, const AutomationPatternPhenomenalDiff* pap_diff = 0);
	void redisplay_track_automations (MtiIdx mti, const PBD::ID& id, const TrackAutomationPattern& tap, const AutomationPatternPhenomenalDiff* tap_diff = 0);
	void redisplay_track_automation_param (MtiIdx mti, const TrackAutomationPattern& tap, const IDParameter& id_param, const RowsPhenomenalDiff* rows_diff = 0);
	void redisplay_track_automation_param_row (MtiIdx mti, CgiIdx cgi, RowIdx row_idx, const TrackAutomationPattern& tap, const IDParameter& id_param);
	void redisplay_audio_track (MtiIdx mti, const AudioTrackPattern& atp, const AudioTrackPatternPhenomenalDiff* atp_diff = 0);

	// Redisplay MIDI region, including notes and automations
	void redisplay_midi_region (MtiIdx mti, MriIdx mri, const MidiRegionPattern& mrp, const MidiRegionPatternPhenomenalDiff* mrp_diff = 0);
	void redisplay_region_notes (MtiIdx mti, MriIdx mri, const MidiNotesPattern& mnp, const MidiNotesPatternPhenomenalDiff* mnp_diff = 0);
	void redisplay_region_automations (MtiIdx mti, MriIdx mri, const MidiRegionAutomationPattern& mrap, const MidiRegionAutomationPatternPhenomenalDiff* mnp_diff = 0);
	void redisplay_region_automation_param (MtiIdx mti, MriIdx mri, const MidiRegionAutomationPattern& mrap, const Evoral::Parameter& param, const RowsPhenomenalDiff* rows_diff = 0);
	void redisplay_region_automation_param_row (MtiIdx mti, MriIdx mri, CgiIdx cgi, RowIdx row_idx, const MidiRegionAutomationPattern& mrap, const Evoral::Parameter& param);
	void redisplay_note_column (MtiIdx mti, MriIdx mri, CgiIdx cgi, const MidiNotesPattern& mnp, const RowsPhenomenalDiff* rows_diff = 0);
	void redisplay_note (MtiIdx mti, MriIdx mri, CgiIdx cgi, RowIdx row_idx, const MidiNotesPattern& mnp);
	void redisplay_note_row (Gtk::TreeModel::Row& row, MtiIdx mti, MriIdx mri, CgiIdx cgi, RowIdx row_idx, const MidiNotesPattern& mnp);
	void note_cell_data (Gtk::CellRenderer* renderer, const Gtk::TreeModel::iterator& iter, MtiIdx mti, CgiIdx cgi, TrackerColumn::NoteType type);
	void redisplay_selection ();
	void redisplay_cell_selection (RowIdx row_idx, ColIdx col_idx);
	void redisplay_note_cell_selection (RowIdx row_idx, const Gtk::TreeViewColumn* col);
	void redisplay_automation_cell_selection (RowIdx row_idx, const Gtk::TreeViewColumn* col);
	void remove_unused_rows ();
	void unset_underline_current_step_edit_cell ();
	void unset_underline_current_step_edit_note_cell ();
	void unset_underline_current_step_edit_automation_cell ();
	void set_underline_current_step_edit_cell ();
	void set_underline_current_step_edit_note_cell ();
	void set_underline_current_step_edit_automation_cell ();

	// Modifier/Accessor
	// Return false if the cell is not defined or if the content type does not
	// match the destination column.
	bool set_cell_content (RowIdx row_idx, ColIdx col_idx, const std::string& text, ColumnContentType type);

	// Return the type of content accepted by the given column: NOTE for the
	// note-name column, VALUE for the numeric columns, EMPTY otherwise.
	ColumnContentType column_content_type (ColIdx col_idx) const;

	// Return the content of a cell or an empty string if it is blank, *** or
	// interpolated.  Used for copy/cut/paste.
	std::string get_cell_content (RowIdx row_idx, ColIdx col_idx) const;

	// Interpolate the values in the current subgrid selection.  This is a no-op
	// unless the selection spans at least two rows and each processed column
	// has values at both the top and bottom selected rows.
	void interpolate_selection ();

	// To align grid header
	int get_time_width () const;
	int get_track_width (MtiIdx mti) const;
	int get_right_separator_width (MtiIdx mti) const;
	int get_track_width_without_right (MtiIdx mti) const;
	int get_track_separator_width () const;

	std::string get_name (MtiIdx mti, const IDParameter& id_param, bool shorten=true) const;

	void set_param_enabled (MtiIdx mti, const IDParameter& id_param, bool enabled);
	bool is_param_enabled (MtiIdx mti, const IDParameter& id_param) const;

	// Render a val with the position to be affected by step editing underlined
	Pango::AttrList char_underline (int ul_idx) const;
	std::pair<std::string, Pango::AttrList> underlined_value (int val) const;
	std::pair<std::string, Pango::AttrList> underlined_value (float val) const;
	std::pair<std::string, Pango::AttrList> underlined_value (const std::string& val_str) const;

	bool is_int_param (MtiIdx mti, MriIdx mri, const IDParameter& id_param) const;

	// Call on user preference change
	void parameter_changed (const std::string& p);
	void color_changed ();

	void scroll_to_current_row ();
	void scroll_to_current_col ();

	// Output the string represention of the current Grid object
	std::string to_string (const std::string& indent = std::string ()) const;

	TrackerEditor& tracker_editor;

	// Map column index to automation parameter and vice versa.  An
	// IDParameter is used instead of Evoral::Parameter to be able to
	// distiguish parameters from different processors.
	typedef boost::bimaps::bimap<int, IDParameter> IndexParamBimap;
	std::vector<IndexParamBimap> col2params; // For each track

	// Current column-schema capacities.  If the pattern ever needs more
	// than these, the model and columns are rebuilt larger.
	size_t capacity_tracks;
	std::vector<size_t> capacity_note_tracks;
	std::vector<size_t> capacity_automation_tracks;

	// Keep track of all visible automation columns across all midi tracks
	std::set<int> visible_automation_columns;

	// Represent patterns across all tracks
	Pattern pattern;

	// Store previous pattern to optimize redisplay_grid by only redisplaying
	// difference
	Pattern prev_pattern;

	static const std::string note_off_str;

	// If the resolution isn't fine enough and multiple notes do not fit in the
	// same row, then this string is printed.
	static const std::string undisplayable_str;

	std::unique_ptr<GridModelColumns> columns;
	Glib::RefPtr<Gtk::ListStore> model;

	// Frozen view of the time column, kept vertically in sync with the grid.
	Gtk::TreeView time_view;

	// Location associated to current cursor
	Temporal::Beats current_beats;
	Gtk::TreeModel::Path current_path;
	RowIdx current_row_idx;
	Gtk::TreeModel::Row current_row;
	ColIdx current_col_idx;
	Gtk::TreeViewColumn* current_col;
	MtiIdx current_mti; // multi track index
	TrackPattern* previous_tp;
	TrackPattern* current_tp;
	MriIdx current_mri; // midi region index
	CgiIdx current_cgi; // column group index
	ColIdx current_pos; // toolbar position, once adjusted

	TrackerColumn::NoteType current_note_type; // NOTE_SEPARATOR means inactive
	TrackerColumn::AutomationType current_automation_type; // AUTOMATION_SEPARATOR means inactive
	bool current_is_note_type;

	// Clock position
	Temporal::timepos_t                  clock_pos;

	// Position associated to edited note and value (this is *not* related to
	// step edit).
	Gtk::TreeModel::Path         edit_path;
	int                          edit_row_idx;
	int                          edit_col;
	int                          edit_mti;
	TrackPattern*                edit_mtp;
	int                          edit_mri;
	int                          edit_cgi;
	Gtk::CellEditable*           editing_editable;

	// Keep track of the last keyval to avoid repeating key (except cursor move)
	guint                        last_keyval;

	// Disable redisplay grid by connect call. Used to avoid lock created when
	// editing. TODO: should probably be replaced by a lock, and have
	// redisplay_grid_connect_call immediately return when such lock is taken.
	bool                         redisplay_grid_connect_call_enabled;

private:
	// Determine whether the current pattern needs more columns than
	// the current schema provides, and rebuild the model + TreeView if
	// necessary.  Returns true if a rebuild took place.
	bool ensure_schema ();

	// Rebuild columns, model and TreeView for a fresh schema.  Called
	// from ensure_schema() when capacity must increase.  If nauto_hint
	// is non-zero, at least that many automation columns are allocated.
	void rebuild_schema (size_t nauto_hint = 0);

	void init_columns ();
	void init_model ();
	void set_models ();
	void connect_tooltips ();
	bool set_tooltip (int x, int y, bool keyboard_tooltip, const Glib::RefPtr<Gtk::Tooltip>& tooltip);
	bool time_view_tooltip (int x, int y, bool keyboard_tooltip, const Glib::RefPtr<Gtk::Tooltip>& tooltip);
	std::string time_tooltip_msg (RowIdx row_idx) const;
	std::string off_note_tooltip_msg (NotePtr off_note, const MidiNotesPattern& mnp, RowIdx row_idx, MtiIdx mti, MriIdx mri);
	std::string on_note_tooltip_msg (NotePtr on_note, const MidiNotesPattern& mnp, RowIdx row_idx, MtiIdx mti, MriIdx mri);
	std::string note_tooltip_msg (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi);
	std::string automation_tooltip_msg (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi);

	// Draw dashed lines at the start and end of each region on top of the
	// rendered cells.  Connected to the TreeView's expose-event signal, which
	// runs after the default cell drawing (see Grid::Grid()).
	bool on_grid_expose (GdkEventExpose* ev);

	// Return the set of global row indices at which the regions of track mti
	// begin or end (the end being the first row past the region).
	std::set<RowIdx> region_boundary_rows (MtiIdx mti) const;

	void connect_events ();
	void setup_tree_view ();
	void setup_time_column ();
	void setup_data_columns ();

	// Give the cells of the grid and the frozen time view the font configured
	// for the tracker editor (UI configuration option "tracker font").
	void apply_cell_font ();

	// The grid and the frozen time column are separate TreeViews, each of
	// which derives its row height from its own cell renderers.  Pin every
	// renderer of both views to a common explicit height so the rows stay
	// aligned even if cell attributes later affect a renderer's natural size.
	void sync_row_height ();
	void queue_row_height_sync ();
	void apply_row_height (int height);
	int  measure_row_content_height ();
public:
	void setup_init_cursor ();
	void setup_init_row ();
	void setup_init_col ();
private:
	void setup_left_separator_column (MtiIdx mti);
	void setup_region_name_column (MtiIdx mti);
	void setup_note_column (MtiIdx mti, CgiIdx cgi);
	void setup_note_channel_column (MtiIdx mti, CgiIdx cgi);
	void setup_note_velocity_column (MtiIdx mti, CgiIdx cgi);
	void setup_note_delay_column (MtiIdx mti, CgiIdx cgi);
	void setup_note_separator_column (MtiIdx mti, CgiIdx cgi);
	void setup_automation_column (MtiIdx mti, CgiIdx cgi);
	void setup_automation_delay_column (MtiIdx mti, CgiIdx cgi);
	void setup_automation_separator_column (MtiIdx mti, CgiIdx cgi);
	void setup_right_separator_column (MtiIdx mti);
	void setup_track_separator_column (MtiIdx mti);

	/////////////////////
	// Action Utils    //
	/////////////////////

	// Move a path by s steps, if wrap is true it wraps around so that it
	// remains within [0, nrows).
	//
	// If jump is true, then do no count steps over undefined cells. If jump is
	// false, then count the steps, and only move if the final cell is defined.
	//
	// If col is a null pointer, then it is ignored, meaning all cells are
	// considered defined. This is used when moving a row with an undefined
	// current cursor.
	void vertical_move (Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col, int s, bool wrap=true, bool jump=false);

	// Move a colnum by s steps, wrapping around so that is remains in the
	// visible columns.  If group is true, then jump directly the next note
	// group (a note group is a note, channel, velocity and delay columns),
	// cycling through the same track.  If track is true, then jump directly to
	// the next track.
	void horizontal_move (int& colnum, const Gtk::TreeModel::Path& path, int s, bool group, bool track, bool jump=false);

	int digit_key_press (GdkEventKey* ev);

	// Shared implementation of the step editing key handlers for columns
	// holding a numerical value (channel, velocity, delay, automation value
	// and automation delay): digits call set_digit, minus/plus are
	// optionally mapped to set_digit (-1) / set_digit (100), cursor keys
	// move the cursor, Return enters cell editing and BackSpace/Delete call
	// delete_fn when provided.
	typedef bool (Grid::*StepDigitFn) (int);
	typedef bool (Grid::*StepVoidFn) ();
	bool step_editing_typed_key_press (GdkEventKey* ev, StepDigitFn set_digit, bool allow_sign, StepVoidFn delete_fn);
	uint8_t pitch_key (GdkEventKey* ev);

	/////////////////////////
	// Non Editing Actions //
	/////////////////////////

	// Move the cursor steps rows downwards, or upwards if steps is
	// negative.
	//
	// If jump is true, then do no count steps over undefined cells. If jump is
	// false, then count the steps, and only move if the final cell is defined.
	void vertical_move_current_cursor (int steps, bool wrap=true, bool jump=false, bool set_playhead=true);

	// Like vertical_move_current_cursor using steps set in the main toolbar
	void vertical_move_current_cursor_default_steps (bool wrap=true, bool jump=false, bool set_playhead=true);

	// Move the row downwards or upwards. Used for when the cursor is undefined
	void vertical_move_current_row (int steps, bool wrap=true, bool jump=false, bool set_playhead=true);

	// Move the current cursor steps columns rightwards, or leftwards if steps
	// is negative.  If group is true, then jump directly the next note group (a
	// note group is a note, channel, velocity and delay columns), cycling
	// through the same track.  If track is true, then jump directly to the next
	// track.
	void horizontal_move_current_cursor (int steps, bool group=false, bool track=false);

	bool move_current_cursor_key_press (GdkEventKey*);

	bool non_editing_key_press (GdkEventKey*);
	bool on_key_press_event (GdkEventKey*);
	bool non_editing_key_release (GdkEventKey*);

	bool key_press (GdkEventKey*);
	bool key_release (GdkEventKey*);
	bool mouse_button_event (GdkEventButton*);
	bool time_view_button_event (GdkEventButton*);
	bool scroll_event (GdkEventScroll*);

	// Return true while the configured range-select modifier is held.
	//
	// This is read from Gtkmm2ext::Keyboard rather than tracked from key
	// press/release events, so losing focus cannot leave a stale modifier
	// state behind.  It also honours Ardour's configurable range-select
	// modifier instead of hard-coding Shift.
	bool is_range_select_modifier_down () const;

	// Return the row index of a tree model path and vice versa
	int to_row_index (const std::string& path_str) const;
	int to_row_index (const Gtk::TreeModel::Path& path) const;
	Gtk::TreeModel::Path to_path (const std::string& path_str) const;
	Gtk::TreeModel::Path to_path (RowIdx row_idx) const;

	// TODO: replace all fucking integer types by int, all over the code!
	int get_row_offset (MtiIdx mti, MriIdx mri) const;
	int get_row_size (MtiIdx mti, MriIdx mri) const;

	// Return the row corresponding to a given row index.  Should only be called
	// with positive or null index, otherwise the output is undetermined.
	Gtk::TreeModel::Row to_row (RowIdx row_idx) const;

	// Return the column index of a tree view column, -1 if col doesn't exist.
	int to_col_index (const Gtk::TreeViewColumn* col);

	// Return the TreeViewColumn pointing to the given column index, or
	// NULL if it doesn't exist.
	Gtk::TreeViewColumn* to_col (ColIdx col_idx);
	const Gtk::TreeViewColumn* to_col (ColIdx col_idx) const;

	// Play note
	void play_note (MtiIdx mti, uint8_t pitch);
	void play_note (MtiIdx mti, uint8_t pitch, uint8_t ch, uint8_t vel);
	void release_note (MtiIdx mti, uint8_t pitch);
	void send_live_midi_event (MtiIdx mti, const uint8_t* buf);

	// Row preview (see preview_row()).  This deliberately keeps its own note
	// state instead of using _note_tracker, so that a preview in progress
	// cannot interfere with notes held from the keyboard or step editing.
	struct PreviewNote {
		int     mti;
		uint8_t pitch;
		uint8_t channel;
		uint8_t velocity;
	};

	// Schedule the note-on and note-off of a preview note, on_ms/off_ms
	// being offsets from the start of the row.
	void schedule_preview_note (const PreviewNote& pn, double on_ms, double off_ms);
	void start_preview_note (const PreviewNote& pn);
	void stop_preview_note (const PreviewNote& pn);
	void end_row_preview ();

	// Light up the row being auditioned, and restore it afterwards.
	void show_preview_row (RowIdx row_idx);
	void hide_preview_row ();

	// Set current cursor
	void set_current_cursor (RowIdx row_idx, Gtk::TreeViewColumn* col, bool set_playhead=false, bool range_select_allowed=true);
	void set_current_cursor (const Gtk::TreeModel::Path& path, Gtk::TreeViewColumn* col, bool set_playhead=false, bool range_select_allowed=true);

	// Return true iff the current column is defined
	bool is_current_col_defined () const;

	// Return true iff the current cursor is defined.
	// WARNING: cannot be const because of is_cell_defined.
	bool is_current_cursor_defined ();

	// Set current row, including drawing row background.  If row_idx is
	// INVALID_ROW then do not do anything.
	void set_current_row (RowIdx row_idx, bool set_playhead=false);
	void set_current_row (const Gtk::TreeModel::Path& path, bool set_playhead=false);

	// Set current col, including selecting track and drawing cursor background
	// and underlining automation
	void set_current_col (Gtk::TreeViewColumn* col);

	// Return true iff the current row is defined. An undefined row may
	// only happen if there is nothing whatsoever to render.
	bool is_current_row_defined ();

	// Set current position (from main toolbar position spinner)
	void set_current_pos (int min_pos, int max_pos);

	// Set selector source or destination
	void set_selector (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col, bool range_select_allowed=true);

	/////////////////////
	// Editing Actions //
	/////////////////////

	////////////////
	// Properties //
	////////////////

	// Check if step edit is enabled
	bool step_edit() const;

	// Check if chord mode is enabled
	bool chord_mode() const;

	// Check if wrap is enabled
	bool wrap() const;

	// Check if jump is enabled
	bool jump() const;

	// Check if stationary (keep the current row vertically centered) is enabled
	bool stationary() const;

	// Check whether a given column is editable. Note, due to technical reasons
	// outside of our control col cannot be const.
public:
	bool is_editable (ColIdx col_idx) const; // Accessed by SubgridSelector
	// TODO: see if we can constify col using const_cast in the code
	bool is_editable (Gtk::TreeViewColumn* col) const;
	bool is_visible (ColIdx col_idx) const;  // Accessed by SubgridSelector
	// TODO: see if we can constify col using const_cast in the code
	bool is_visible (Gtk::TreeViewColumn* col) const;

	// Check if the cell is defined and editable
	// Warning: can't be const because of to_col_index
	bool is_cell_defined (RowIdx row_idx, ColIdx col_idx); // Accessed by SubgridSelector
private:
	bool is_cell_defined (RowIdx row_idx, const Gtk::TreeViewColumn* col);
	bool is_cell_defined (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col);
	bool is_region_defined (const Gtk::TreeModel::Path& path, MtiIdx mti) const;
	bool is_region_defined (RowIdx row_idx, MtiIdx mti) const;
	bool is_automation_defined (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const;

	// Check if the cell is blank, that is it is defined and editable but
	// contains no datum. Warning: cannot be const due to is_cell_defined.
	bool is_cell_blank (RowIdx row_idx, const Gtk::TreeViewColumn* col);
	bool is_cell_blank (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col);

	// Return true iff the given note/automation column indices address an
	// allocated model column.  Used to make redisplay_* robust against
	// separator / non-data columns and stale indices.
	bool is_valid_note_column (MtiIdx mti, CgiIdx cgi) const;
	bool is_valid_automation_column (MtiIdx mti, CgiIdx cgi) const;

	// Return the content type accepted by the given column.
	ColumnContentType column_content_type (const Gtk::TreeViewColumn* col) const;

	// Return true iff the content can be pasted into the given column.
	bool is_cell_content_compatible (const Gtk::TreeViewColumn* col, ColumnContentType type) const;

	// Return mti corresponding col, or -1 if invalid
	MtiIdx to_mti (const Gtk::TreeViewColumn* col) const;

	// Return cgi (either note or automation) corresponding to col, or -1 if invalid
	CgiIdx to_cgi (const Gtk::TreeViewColumn* col) const;

	// Return mri corresponding to the cell at the given path and col, or -1 if
	// invalid. Note: method cannot be cosnt due to the use of to_row_index.
	int to_mri (const Gtk::TreeModel::Path& path, const Gtk::TreeViewColumn* col) const;

	// Return respectively note or auto type of the given col
	TrackerColumn::NoteType get_note_type (const Gtk::TreeViewColumn* col) const;
	TrackerColumn::AutomationType get_automation_type (const Gtk::TreeViewColumn* col) const;

	// Return true iff the given col corresponds to a note name, channel,
	// velocity or delay.
	bool is_note_type (const Gtk::TreeViewColumn* col) const;

	// Return true iff the given col corresponds to an automation, or automation
	// delay.
	bool is_automation_type (const Gtk::TreeViewColumn* col) const;

	/**
	 * Select the current track on the public editor
	 */
	void select_current_track ();

public:
	/**
	 * Call MidiTrack::set_step_editing on the current (or previous)
	 * track, if it is a midi track.
	 */
	void set_step_editing_current_track ();
	void unset_step_editing_current_track ();
	void unset_step_editing_previous_track ();

	/**
	 * Call many times per second to read the midi ring buffer of the
	 * midi track step editor.  For now it always returns true (meaning
	 * checking should repeat, seemingly.
	 */
	bool step_editing_check_midi_event ();

private:
	bool step_editing_key_press (GdkEventKey*);
	bool step_editing_key_release (GdkEventKey*);
	bool step_editing_note_key_press (GdkEventKey*);
	bool step_editing_set_on_note (uint8_t pitch, bool play=true);
	bool step_editing_set_on_note (uint8_t pitch, uint8_t ch, uint8_t vel, bool play=true);
	bool step_editing_set_off_note ();
	bool step_editing_delete_note ();

	bool step_editing_note_channel_key_press (GdkEventKey*);
	bool step_editing_set_note_channel_digit (int digit);
	bool step_editing_set_note_channel (uint8_t ch);
	bool step_editing_note_velocity_key_press (GdkEventKey*);
	bool step_editing_set_note_velocity_digit (int digit);
	bool step_editing_set_note_velocity (uint8_t vel);
	bool step_editing_note_delay_key_press (GdkEventKey*);
	bool step_editing_set_note_delay (int digit);
	bool step_editing_delete_note_delay ();

	bool step_editing_automation_key_press (GdkEventKey*);
	bool step_editing_set_automation_value (int digit);
	bool step_editing_delete_automation ();
	bool step_editing_automation_delay_key_press (GdkEventKey*);
	bool step_editing_set_automation_delay (int digit);
	bool step_editing_delete_automation_delay ();

	// Whether a note or automation is dispayable, if not then it's
	// content is replaced by ***
	bool is_note_displayable (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const;
	bool is_automation_displayable (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const;
	bool is_automation_displayable (RowIdx row_idx, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const;

	// Get note from path, mti and cgi
	NotePtr get_on_note (const std::string& path, MtiIdx mti, CgiIdx cgi) const;
	NotePtr get_on_note (const Gtk::TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const;
	NotePtr get_on_note (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const;
	NotePtr get_off_note (const std::string& path, MtiIdx mti, CgiIdx cgi) const;
	NotePtr get_off_note (const Gtk::TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const;
	NotePtr get_off_note (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const;

	// Get on/off note delay
	int get_on_note_delay (NotePtr on_note, RowIdx row_idx, MtiIdx mti, MriIdx mri) const;
	int get_off_note_delay (NotePtr off_note, RowIdx row_idx, MtiIdx mti, MriIdx mri) const;

	// Get on or off note from path, mti and cgi.
	NotePtr get_note (RowIdx row_idx, MtiIdx mti, CgiIdx cgi) const;
	NotePtr get_note (const std::string& path, MtiIdx mti, CgiIdx cgi) const;
	NotePtr get_note (const Gtk::TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const;

	// Return true iff there is at least on or off note at this position.
	bool has_note (const Gtk::TreeModel::Path& path, MtiIdx mti, CgiIdx cgi) const;

	void editing_note_started (Gtk::CellEditable*, const std::string& path, MtiIdx mti, CgiIdx cgi);
	void editing_note_channel_started (Gtk::CellEditable*, const std::string& path, MtiIdx mti, CgiIdx cgi);
	void editing_note_velocity_started (Gtk::CellEditable*, const std::string& path, MtiIdx mti, CgiIdx cgi);
	void editing_note_delay_started (Gtk::CellEditable*, const std::string& path, MtiIdx mti, CgiIdx cgi);
	void editing_automation_started (Gtk::CellEditable*, const std::string& path, MtiIdx mti, CgiIdx cgi);
	void editing_automation_delay_started (Gtk::CellEditable*, const std::string& path, MtiIdx mti, CgiIdx cgi);
	void editing_started (Gtk::CellEditable*, const std::string& path, MtiIdx mti, CgiIdx cgi);

	void clear_editables ();
	void editing_canceled ();

	// Midi note callbacks
	uint8_t parse_pitch (const std::string& text) const;
	void note_edited (const std::string& path, const std::string& text);
	void set_note_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text);

	// Set a new on note (resp. off note, or none) on the grid. The
	// return pair of set_on_note is the channel and velocity of the
	// new note. It is returned to be passed to play_note.
	std::pair<uint8_t, uint8_t> set_on_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, uint8_t pitch);
	std::pair<uint8_t, uint8_t> set_on_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, uint8_t pitch, uint8_t ch, uint8_t vel);
	void set_off_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi);
	void delete_note (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi);

	// Remove all on notes at the given cell, recording the removals in cmd.
	void remove_on_notes_update_cmd (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, ARDOUR::MidiModel::NoteDiffCommand* cmd);

	// Create a note starting at start with the given length, add it to cmd and
	// pre-emptively add it to the pattern so that it knows in which track it is
	// supposed to be.  Return the new note.
	NotePtr add_new_note (MtiIdx mti, MriIdx mri, CgiIdx cgi, Temporal::Beats start, Temporal::Beats length,
	                      uint8_t pitch, uint8_t ch, uint8_t vel, ARDOUR::MidiModel::NoteDiffCommand* cmd);

	void note_channel_edited (const std::string& path, const std::string& text);
	void set_note_channel_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text);
	void set_note_channel (MtiIdx mti, MriIdx mri, NotePtr note, int ch);

	void note_velocity_edited (const std::string& path, const std::string& text);
	void set_note_velocity_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text);
	void set_note_velocity (MtiIdx mti, MriIdx mri, NotePtr note, int vel);

	void note_delay_edited (const std::string& path, const std::string& text);
	void set_note_delay_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text);
	void set_note_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, int delay);
	void set_note_delay_update_cmd (NotePtr on_note,  NotePtr off_note, RowIdx row_idx, MtiIdx mti, MriIdx mri, int delay, ARDOUR::MidiModel::NoteDiffCommand* cmd);

	// Interpolation helpers.  The note helper returns false when the cell is
	// not defined, not displayable, or has no note; the automation helpers
	// return false when the cell is undefined or not displayable.
	bool note_interpolation_value (RowIdx row_idx, const Gtk::TreeViewColumn* col,
	                               MtiIdx mti, CgiIdx cgi,
	                               TrackerColumn::NoteType note_type,
	                               MriIdx& mri, NotePtr& on_note, NotePtr& off_note,
	                               double& value);
	void set_interpolated_note_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi,
	                                  TrackerColumn::NoteType note_type,
	                                  NotePtr on_note, NotePtr off_note, int value);
	bool automation_interpolation_value (RowIdx row_idx, const Gtk::TreeViewColumn* col,
	                                     MtiIdx mti, CgiIdx cgi, const IDParameter& id_param,
	                                     MriIdx& mri, bool& has_event, double& value);
	bool automation_interpolation_delay (RowIdx row_idx, const Gtk::TreeViewColumn* col,
	                                     MtiIdx mti, CgiIdx cgi, const IDParameter& id_param,
	                                     MriIdx& mri, int& delay);

	// Return parameter at mti and automation cgi. Return the empty parameter if
	// undefined.
	IDParameter get_id_param (MtiIdx mti, CgiIdx cgi) const;

	// Return cgi associated to id_param at mti. If undefined for param return -1.
	CgiIdx to_cgi (MtiIdx mti, const PBD::ID& id, const Evoral::Parameter& param) const;
	CgiIdx to_cgi (MtiIdx mti, const IDParameter& id_param) const;

	void automation_edited (const std::string& path, const std::string& text);

	// Return the sequence in chronological order of BBTs of each value at the
	// given location.
	std::vector<Temporal::BBT_Time> get_automation_bbt_seq(RowIdx rowi, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const;

	// Return a pair with some automation value at the given location and
	// whether it is defined or not.  If multiple automation values exist at
	// this location, then return one of them, not necessarily the ealiest
	// one.
	std::pair<double, bool> get_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const;

	// Check if the given location has at aleast one automation value.
	bool has_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const;

	// Return a sequence in chronological order of automation values at the
	// given location.
	std::vector<double> get_automation_value_seq (RowIdx rowi, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const;

	// Return the interpolation value (or default) of an automation at the given
	// location.
	double get_automation_interpolation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const;
	double get_automation_interpolation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const;

	// Set the automation value at the given location.
	void set_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, double val);

	// Delete the automation value at a diven location.  TODO: what if there
	// are multiple values?
	void delete_automation_value (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx automation_cgi);

	// Get a sequence in chronological order of automation delays in tick at the
	// given location.
	std::vector<int> get_automation_delay_seq (RowIdx rowi, MtiIdx mti, MriIdx mri, const IDParameter& id_param) const;

	// Like set_automation_value but provide a text representating the
	// value instead of value itself.  If empty then it deletes the
	// value instead.
	void set_automation_value_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text);

	void automation_delay_edited (const std::string& path, const std::string& text);
	std::pair<int, bool> get_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const; // return (0, false) if undefined
	bool has_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const; // Whether automation is defined (regardless of whether it is null)
	void set_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, int delay);
	void delete_automation_delay (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi);
	void set_automation_delay_text (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi, const std::string& text);

	// Return lower and upper bounds of the given parameter
	double lower (RowIdx row_idx, MtiIdx mti, const IDParameter& id_param) const;
	double upper (RowIdx row_idx, MtiIdx mti, const IDParameter& id_param) const;

private:
	// Apply command at mti and mri, if not nullptr.
	void apply_command (MtiIdx mti, MriIdx mri, ARDOUR::MidiModel::NoteDiffCommand* cmd);

	void follow_playhead (Temporal::timepos_t);

	/**
	 * Create a string of n blank chars.
	 */
	static const char blank_char = '-';

	/**
	 * Check whether a string is blank such as "----"
	 */
	static bool is_blank (const std::string& str);

	/**
	 * Create blank strings for note, channel, velocity, delay and automation
	 */
	const std::string& mk_note_blank () const;
	const std::string& mk_ch_blank () const;
	const std::string& mk_vel_blank () const;
	const std::string& mk_delay_blank () const;
	const std::string& mk_automation_blank () const;

	/**
	 * Skip processing a note cell if it is filled with *** and the feature to
	 * overwrite *** is disabled.
	 */
	bool skip_note_stars (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const;

	/**
	 * Skip processing an automation cell if it is filled with *** and the
	 * feature to overwrite *** is disabled.
	 */
	bool skip_automation_stars (RowIdx row_idx, MtiIdx mti, MriIdx mri, CgiIdx cgi) const;

	// Map column index to automation cgi and vice versa
	typedef boost::bimaps::bimap<int, int> IndexBimap;

	// Dynamic column-index lookups.  These are filled when the
	// TreeView columns are appended and are stable between rebuilds
	// (but values change after rebuilds).
	std::vector<std::vector<int> > note_colnums;
	std::vector<std::vector<int> > note_channel_colnums;
	std::vector<std::vector<int> > note_velocity_colnums;
	std::vector<std::vector<int> > note_delay_colnums;
	std::vector<std::vector<int> > note_separator_colnums;
	std::vector<std::vector<int> > automation_colnums;
	std::vector<std::vector<int> > automation_delay_colnums;
	std::vector<std::vector<int> > automation_separator_colnums;

	// Columns
	std::unique_ptr<Gtk::TreeViewColumn> time_column;
	std::vector<std::unique_ptr<Gtk::TreeViewColumn> > left_separator_columns;
	std::vector<std::unique_ptr<Gtk::TreeViewColumn> > region_name_columns;
	std::vector<std::vector<std::unique_ptr<NoteColumn> > > note_columns;
	std::vector<std::vector<std::unique_ptr<ChannelColumn> > > channel_columns;
	std::vector<std::vector<std::unique_ptr<VelocityColumn> > > velocity_columns;
	std::vector<std::vector<std::unique_ptr<DelayColumn> > > delay_columns;
	std::vector<std::vector<std::unique_ptr<Gtk::TreeViewColumn> > > note_separator_columns;
	std::vector<std::vector<std::unique_ptr<AutomationColumn> > > automation_columns;
	std::vector<std::vector<std::unique_ptr<AutomationDelayColumn> > > automation_delay_columns;
	std::vector<std::vector<std::unique_ptr<Gtk::TreeViewColumn> > > automation_separator_columns;
	std::vector<std::unique_ptr<Gtk::TreeViewColumn> > right_separator_columns;
	std::vector<std::unique_ptr<Gtk::TreeViewColumn> > track_separator_columns;

	// Map column index to automation cgi per track
	std::vector<IndexBimap> col2auto_cgi;

	// Gain, trim, mute and pan columns per midi track
	std::vector<int> gain_columns;
	std::vector<int> trim_columns; // TODO: support audio tracks
	std::vector<int> mute_columns;
	std::vector<std::vector<int> > pan_columns;

	// List of column indices currently unassigned to an automation per midi track
	std::vector<std::set<int> > available_automation_columns;

	// Colors from config
	// The colors below are stored in the model-native Gdk representation so
	// that they can be written to the model's color columns without any
	// per-cell conversion or string formatting.
	Gdk::Color gtk_bases_color;
	Gdk::Color beat_background_color;
	Gdk::Color bar_background_color;
	Gdk::Color background_color;
	Gdk::Color active_foreground_color;
	Gdk::Color passive_foreground_color;
	Gdk::Color cursor_color;
	Gdk::Color current_row_color;
	Gdk::Color current_edit_row_color;
	Gdk::Color selection_color;
	Gdk::Color preview_row_color;

	// Keep track of phenomenal differences between prev_pattern and pattern so
	// speed up redisplay_grid
	PatternPhenomenalDiff _phenomenal_diff;

	// A single edit typically emits several model signals (ContentsChanged,
	// PropertyChanged, StateChanged, ...), and every one of them used to run
	// the whole pattern update.  redisplay_grid_connect_call() only schedules
	// one redisplay per event loop turn instead.
	sigc::connection _redisplay_idle;
	bool on_redisplay_idle ();

	// Coalesced pending sync_row_height() (e.g. after a font/DPI change).
	sigc::connection _row_height_idle;

	// Run a scheduled coalesced redisplay right away, if any, so that code
	// which is about to read the pattern (cursor moves, cell lookups) sees an
	// up to date model.
	void flush_pending_redisplay ();

	// Numeric base (10 or 16) last used to render the grid.  Toggling hex
	// changes the base, which the phenomenal diff does not capture, so a base
	// change forces a full redisplay in redisplay_grid().
	int _last_base;

	// Set when the next redisplay_grid() must repaint everything because the
	// model rows were dropped or the previous-pattern snapshot no longer matches
	// the displayed content (e.g. after Grid::setup() when the edited region
	// selection changes).
	bool _force_full_redisplay;

	// True while the model has just been created and its rows have not yet
	// been fully painted.  Note cells can then be left empty and rendered by
	// note_cell_data (), rather than writing blank/default values for every
	// row and column group.
	bool _fresh_rows;

	// Left/right separator background color last applied per track, together
	// with the number of rows it was applied to.  Lets
	// redisplay_left_right_separator_columns() avoid rewriting every row when
	// nothing changed.
	std::vector<std::optional<Gdk::Color> > _left_right_separator_color;
	int _left_right_separator_nrows;

	// Stack keeping track of when to skip follow_playhead to avoid
	// inconsistencies due to the delays between calling set_current_cursor with
	// set_playhead set to true and Ardour actually setting the playhead.
	//
	// TODO: maybe make sure that it is thread safe.
	std::stack<int> skip_follow_playhead;

	// Notes currently sounding because of preview_row(), the pending
	// timeouts of the current preview (note-ons and note-offs still to be
	// delivered), and the row highlighted while it is auditioned.
	std::vector<PreviewNote>      _preview_notes;
	std::vector<sigc::connection> _preview_connections;
	int                           _preview_row_idx;

	// Channel-aware state of notes held during step/chord entry.  Counting
	// voices also handles repeated pitches correctly.
	ARDOUR::MidiNoteTracker _note_tracker;

	// Mapping from pitch to channel of the current pressed keys, so
	// that release_note knows what is the channel of the note to
	// release.
	std::map<uint8_t, uint8_t> pressed_keys_pitch_to_channel;

	// Mapping PC keyboard key to note pitch
	PianoKeyBindings _keyboard_layout;

	// Subgrid Selector
public:
	SubgridSelector _subgrid_selector; // TODO: used by MainToolBar move to public officially
};

} // ~namespace tracker

#endif /* __ardour_tracker_tracker_grid_h_ */
