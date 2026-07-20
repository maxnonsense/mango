// Niri-style "zoom-out" overview.
//
// Every workspace (tag) occupies its own horizontal line, stacked vertically.
// Every window keeps its real size and position (from overview_backup_geom),
// only scaled down. A single global camera is centered on the focused window,
// so we see the focused window in the middle with its neighbours and the
// adjacent workspaces peeking in from the sides / above / below.
//
// A virtual point P maps to the screen as:
//     screen = screen_center + (P - focused_center) * zoom
// where the focused window's center is the camera anchor. Workspaces are
// stacked in virtual space by offsetting each window's Y by
//     (row - focus_row) * row_stride
// with row = 1-based workspace index of the window.

// Pick the camera anchor: the focused client on this monitor, or the first
// visible client as a fallback.
static Client *overview_anchor_client(Monitor *m) {
	if (m->sel && m->sel->mon == m && VISIBLEON(m->sel, m) &&
		!m->sel->isunglobal && !client_is_x11_popup(m->sel))
		return m->sel;

	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m)
			continue;
		if (VISIBLEON(c, m) && !c->isunglobal && !client_is_x11_popup(c))
			return c;
	}
	return NULL;
}

void overview_niri(Monitor *m) {
	if (m->visible_clients == 0)
		return;

	float zoom = config.overview_zoom;
	if (zoom <= 0.05f || zoom > 1.0f)
		zoom = 0.5f;

	// Vertical distance (in virtual/real coords) between two workspace lines.
	float row_stride =
		(float)m->w.height * (1.0f + config.overview_row_gap_ratio);

	Client *anchor = overview_anchor_client(m);

	int focus_row = 1;
	float anchor_cx, anchor_cy;
	if (anchor) {
		focus_row = (int)get_tags_first_tag_num(anchor->tags);
		anchor_cx =
			anchor->overview_backup_geom.x + anchor->overview_backup_geom.width / 2.0f;
		anchor_cy = anchor->overview_backup_geom.y +
					anchor->overview_backup_geom.height / 2.0f;
	} else {
		anchor_cx = m->w.x + m->w.width / 2.0f;
		anchor_cy = m->w.y + m->w.height / 2.0f;
	}

	// The focused window's row is the reference line (offset 0).
	float screen_cx = m->w.x + m->w.width / 2.0f;
	float screen_cy = m->w.y + m->w.height / 2.0f;

	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m)
			continue;
		if (!VISIBLEON(c, m) || c->isunglobal || client_is_x11_popup(c))
			continue;

		float w = c->overview_backup_geom.width;
		float h = c->overview_backup_geom.height;
		if (w <= 0 || h <= 0) {
			w = 100.0f;
			h = 100.0f;
		}

		int row = (int)get_tags_first_tag_num(c->tags);

		// Virtual (real, workspace-stacked) top-left corner.
		float real_x = c->overview_backup_geom.x;
		float real_y = c->overview_backup_geom.y +
					   (float)(row - focus_row) * row_stride;

		// Apply the camera transform to the top-left corner and scale the size.
		float x_scaled = screen_cx + (real_x - anchor_cx) * zoom;
		float y_scaled = screen_cy + (real_y - anchor_cy) * zoom;
		float w_scaled = w * zoom;
		float h_scaled = h * zoom;

		struct wlr_box box = {
			.x = (int)(x_scaled + 0.5f),
			.y = (int)(y_scaled + 0.5f),
			.width = (int)(w_scaled + 0.5f),
			.height = (int)(h_scaled + 0.5f),
		};

		client_tile_resize(c, box, 0);
	}
}

void create_jump_hints(Monitor *m) {
	const char jump_labels[] = "HJKLASDFGQWERTYUIOPZXCVBNM";
	int label_idx = 0;
	Client *c;

	wl_list_for_each(c, &clients, link) {
		if (VISIBLEON(c, m) && !c->isunglobal && !client_is_x11_popup(c)) {
			if (label_idx >= 26)
				break;
			char c_char = jump_labels[label_idx];
			c->jump_char = c_char;

			char label_text[2] = {c_char, '\0'};
			mango_jump_label_node_update(c->jump_label_node, label_text,
										 m->wlr_output->scale);
			wlr_scene_node_set_enabled(&c->jump_label_node->scene_buffer->node,
									   true);
			wlr_scene_node_raise_to_top(
				&c->jump_label_node->scene_buffer->node);
			wlr_scene_node_set_position(
				&c->jump_label_node->scene_buffer->node,
				c->geom.width / 2 - c->jump_label_node->logical_width / 2,
				c->geom.height / 2 - c->jump_label_node->logical_height / 2);
			label_idx++;
		}
	}
}

void begin_jump_mode(Monitor *m) { m->is_jump_mode = 1; }

void finish_jump_mode(Monitor *m) {
	if (!m->is_jump_mode)
		return;

	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (VISIBLEON(c, m)) {
			if (c->jump_label_node->scene_buffer->node.enabled) {
				c->jump_char = '\0';
				wlr_scene_node_set_enabled(
					&c->jump_label_node->scene_buffer->node, false);
			}
		}
	}
	m->is_jump_mode = 0;
}

void overview(Monitor *m) {
	overview_niri(m);

	if (m->is_jump_mode) {
		create_jump_hints(m);
	}
}
