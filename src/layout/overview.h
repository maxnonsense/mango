// Niri-style "zoom-out" overview.
//
// Every workspace (tag) occupies its own horizontal line, stacked vertically.
// Every window keeps its real size and position (from overview_backup_geom),
// only scaled down.
//
// The camera has two independent parts:
//   * Vertical: the focused workspace's band is centered on screen; other
//     workspaces sit above/below by (row - focus_row) * row_stride. This only
//     depends on WHICH workspace is focused, not which window inside it, so a
//     horizontal focus move never shifts anything vertically.
//   * Horizontal: each workspace row is scrolled independently to center its
//     own active window (its most-recently-focused window, from the focus
//     stack). Switching focus horizontally therefore scrolls ONLY the current
//     workspace; every other workspace stays perfectly still.
//
// A window's top-left corner (real_x, virt_y) maps to the screen as:
//     screen_x = screen_center_x + (real_x - row_anchor_x[row]) * zoom
//     screen_y = screen_center_y + (virt_y - band_center_y)     * zoom

// One slot per possible tag (LENGTH(tags) can be up to 32), plus room for the
// 1-based index and a guard entry.
#define OV_MAX_ROWS (LENGTH(tags) + 2)

// Pick the focused client on this monitor, or the first visible one as a
// fallback (used only to decide which workspace row is centered).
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
	int focus_row = anchor ? (int)get_tags_first_tag_num(anchor->tags) : 1;
	// When navigating to an empty workspace in overview there is no window to
	// follow, so center the requested (empty) workspace band explicitly.
	if (m->ov_focus_tag >= 1 && m->ov_focus_tag <= LENGTH(tags))
		focus_row = (int)m->ov_focus_tag;

	// Per-row horizontal anchor = center-x of that row's active window. Walk the
	// focus stack (most-recently-focused first) so each row's anchor is the last
	// window that was focused there; this is stable while another row scrolls.
	float row_anchor_x[OV_MAX_ROWS];
	bool row_has_anchor[OV_MAX_ROWS] = {false};
	Client *fc;
	wl_list_for_each(fc, &fstack, flink) {
		if (fc->mon != m)
			continue;
		if (!VISIBLEON(fc, m) || fc->isunglobal || client_is_x11_popup(fc))
			continue;
		int r = (int)get_tags_first_tag_num(fc->tags);
		if (r < 1 || r >= OV_MAX_ROWS || row_has_anchor[r])
			continue;
		row_anchor_x[r] = fc->overview_backup_geom.x +
						  fc->overview_backup_geom.width / 2.0f;
		row_has_anchor[r] = true;
	}
	// The focused window is always its row's anchor (keeps it centered).
	if (anchor && focus_row >= 1 && focus_row < OV_MAX_ROWS) {
		row_anchor_x[focus_row] = anchor->overview_backup_geom.x +
								  anchor->overview_backup_geom.width / 2.0f;
		row_has_anchor[focus_row] = true;
	}

	float screen_cx = m->w.x + m->w.width / 2.0f;
	float screen_cy = m->w.y + m->w.height / 2.0f;
	// Vertical anchor: the center of the focused workspace's band (row offset 0).
	float band_center_y = m->w.y + m->w.height / 2.0f;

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
		float anchor_x = (row >= 1 && row < OV_MAX_ROWS && row_has_anchor[row])
							 ? row_anchor_x[row]
							 : c->overview_backup_geom.x + w / 2.0f;

		// Virtual top-left corner: real x, real y shifted by the row's band.
		float real_x = c->overview_backup_geom.x;
		float virt_y = c->overview_backup_geom.y +
					   (float)(row - focus_row) * row_stride;

		float x_scaled = screen_cx + (real_x - anchor_x) * zoom;
		float y_scaled = screen_cy + (virt_y - band_center_y) * zoom;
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

// Recompute the real (non-overview) tiled geometry for every window on `tagmask`
// and store it back into their overview_backup_geom, so the overview always
// shows each workspace in its true tiled layout (never stale/overlapping slots).
// Runs the real layout in a temporary single-tag, non-overview context; nothing
// is rendered in between, so the subsequent overview arrange overwrites the
// transient geoms before the next frame.
//
// seed_from_backup: when true, seed the layout from each window's
// overview_backup_geom (used mid-overview, where c->geom already holds the
// scaled overview position); when false, seed from the live c->geom (used on
// overview entry, where c->geom still holds the real position).
void overview_reflow_tag(Monitor *m, uint32_t tagmask, bool seed_from_backup) {
	uint32_t tagidx = get_tags_first_tag_num(tagmask);
	if (tagidx < 1)
		return;

	int32_t save_ov = m->isoverview;
	uint32_t save_ts0 = m->tagset[0], save_ts1 = m->tagset[1];
	uint32_t save_seltags = m->seltags;
	uint32_t save_curtag = m->pertag->curtag;

	m->isoverview = 0;
	m->seltags = 0;
	m->tagset[0] = tagmask & TAGMASK;
	m->pertag->curtag = tagidx;

	Client *tc;
	if (seed_from_backup) {
		wl_list_for_each(tc, &clients, link) {
			if (tc->mon == m && (tc->tags & tagmask) && !tc->iskilling &&
				!tc->isunglobal && !tc->isfloating &&
				!client_is_x11_popup(tc) &&
				tc->overview_backup_geom.width > 0 &&
				tc->overview_backup_geom.height > 0) {
				tc->geom = tc->overview_backup_geom;
			}
		}
	}

	overview_reflowing = true;
	pre_caculate_before_arrange(m, false, false, true);
	if (m->pertag->ltidxs[tagidx]->arrange)
		m->pertag->ltidxs[tagidx]->arrange(m);
	overview_reflowing = false;

	// Capture the fresh real slots back into the overview backups.
	wl_list_for_each(tc, &clients, link) {
		if (tc->mon == m && (tc->tags & tagmask) && !tc->iskilling &&
			!tc->isunglobal && !tc->isfloating && !client_is_x11_popup(tc)) {
			tc->overview_backup_geom = tc->geom;
		}
	}

	m->isoverview = save_ov;
	m->tagset[0] = save_ts0;
	m->tagset[1] = save_ts1;
	m->seltags = save_seltags;
	m->pertag->curtag = save_curtag;
}

// Configure the real surfaces of a tag's windows to their true (backed-up)
// tiled size while the overview is open. Normally ov_no_resize keeps windows at
// their pre-overview size and the camera just scales them, but after an
// explicit resize/proportion change the target box has a new aspect ratio; a
// surface still at the old size would be scaled non-uniformly (stretched). By
// resizing the surface for real the camera's uniform down-scale looks correct.
// Windows on the shown tag are live, so this does not hit the stale-buffer
// problem that blocks resizing hidden windows during a reflow.
void overview_apply_real_size(Monitor *m, uint32_t tagmask) {
	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m || !(c->tags & tagmask) || c->iskilling ||
			c->isfloating || c->isunglobal || client_is_x11_popup(c) ||
			!client_surface(c)->mapped)
			continue;
		struct wlr_box g = c->overview_backup_geom;
		if (g.width <= 2 * (int32_t)c->bw || g.height <= 2 * (int32_t)c->bw)
			continue;
		// client_set_size reads c->geom for the x11 path and to skip no-ops, so
		// point it at the real geometry across the call, then restore (the camera
		// resets c->geom to the scaled box on the next arrange).
		struct wlr_box saved = c->geom;
		c->geom = g;
		client_set_size(c, g.width - 2 * c->bw, g.height - 2 * c->bw);
		c->geom = saved;
	}
}

// Reflow every workspace that has tiled windows, so on overview entry all
// windows sit in their true tiled positions regardless of how their geometry
// came to be (e.g. windows moved onto a tag that was never viewed/tiled). This
// is idempotent for already-correctly-tiled workspaces.
void overview_reflow_all(Monitor *m) {
	bool done[OV_MAX_ROWS] = {false};
	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m || c->isunglobal || c->isfloating ||
			client_is_x11_popup(c) || c->isminimized ||
			!client_surface(c)->mapped)
			continue;
		int r = (int)get_tags_first_tag_num(c->tags);
		if (r < 1 || r >= OV_MAX_ROWS || done[r])
			continue;
		done[r] = true;
		overview_reflow_tag(m, get_tags_first_tag(c->tags), false);
	}
}

// Place a window that was just mapped while the overview is open: give it the
// same per-window overview state the others got on entry, re-tile its (the
// focused window's) workspace so it lands in a real slot next to its
// neighbours, then focus it so the camera scrolls that row to center it.
void overview_place_new_client(Client *c) {
	Monitor *m = c->mon;
	if (!m || !m->isoverview || c->isfloating || c->isunglobal ||
		client_is_unmanaged(c) || client_is_x11_popup(c))
		return;

	c->overview_isfloatingbak = 0;
	c->animation.overining = true;
	c->overview_backup_bw = c->bw = c->isnoborder ? 0 : config.borderpx;
	client_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT |
							WLR_EDGE_RIGHT);

	overview_reflow_tag(m, c->tags, true);

	focusclient(c, 1);
	arrange(m, false, false);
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
