// ---------------------------------------------------------------------------
// niri-style vertical navigation for the (horizontal) scroller layout.
//
// A scroller workspace is a horizontal strip of columns; a column is a vertical
// stack of windows. Up/Down move focus (or the window) within the column, and
// at the column's top/bottom edge they cross to the workspace above/below.
//
// Everything here works identically in the normal view and in the overview: it
// keys off the FOCUSED window's tag (not m->pertag->curtag, which is 0 in
// overview) and re-tiles via arrange (overview) or the scroller layout (normal).
// ---------------------------------------------------------------------------

// The workspace the navigation acts on: in overview that is the focused window's
// tag (curtag is meaningless there); otherwise the currently viewed tag.
static uint32_t scroller_nav_tag(Monitor *m) {
	if (m->isoverview) {
		// When parked on an empty workspace the camera is pinned there even
		// though m->sel still points at a window on another workspace.
		if (m->ov_focus_tag >= 1 && m->ov_focus_tag <= LENGTH(tags))
			return m->ov_focus_tag;
		if (m->sel && (m->sel->tags & TAGMASK))
			return get_tags_first_tag_num(m->sel->tags);
	}
	return get_tags_first_tag_num(m->tagset[m->seltags]);
}

// Is `tagnum` laid out with the horizontal scroller?
static bool scroller_nav_enabled(Monitor *m, uint32_t tagnum) {
	if (!m || tagnum < 1 || tagnum > LENGTH(tags))
		return false;
	const Layout *l = m->pertag->ltidxs[tagnum];
	return l && l->id == SCROLLER;
}

// Find c's scroller node in a specific tag's state (not the current tag).
static struct ScrollerStackNode *scroller_node_at(Client *c, uint32_t tagnum) {
	if (!c || !c->mon || tagnum < 1 || tagnum > LENGTH(tags))
		return NULL;
	struct TagScrollerState *st = c->mon->pertag->scroller_state[tagnum];
	return st ? find_scroller_node(st, c) : NULL;
}

// Geometry to use for horizontal alignment: the real tiled slot. In overview the
// live geom is the scaled camera box, so use the backed-up real geometry.
static struct wlr_box scroller_nav_geom(Monitor *m, Client *c) {
	return m->isoverview ? c->overview_backup_geom : c->geom;
}

static int32_t scroller_count_on_tag(Monitor *m, uint32_t tagnum) {
	uint32_t mask = 1u << (tagnum - 1);
	int32_t n = 0;
	Client *c;
	wl_list_for_each(c, &clients, link)
		if (c->mon == m && (c->tags & mask) && ISSCROLLTILED(c))
			n++;
	return n;
}

static bool scroller_occupied_in_dir(Monitor *m, uint32_t cur, int32_t step) {
	if (step < 0) {
		for (int32_t t = (int32_t)cur - 1; t >= 1; t--)
			if (get_tag_status(t, m))
				return true;
	} else {
		for (int32_t t = (int32_t)cur + 1; t <= (int32_t)LENGTH(tags); t++)
			if (get_tag_status(t, m))
				return true;
	}
	return false;
}

// Is c a real, tiled scroller window currently living on `tagnum`? (Read from
// the client list, which -- unlike the per-tag scroller state -- is never stale
// for a workspace that hasn't been re-arranged since a window left it.)
static bool scroller_on_tag(Monitor *m, Client *c, uint32_t tagnum) {
	return c && c->mon == m && !c->iskilling && ISSCROLLTILED(c) &&
		   (c->tags & (1u << (tagnum - 1)));
}

// Most-recently-focused window of the column `rep` belongs to. Columns share an
// x position, so membership is determined by x rather than the stack links.
static Client *scroller_column_focus(Monitor *m, uint32_t tagnum, Client *rep) {
	int32_t colx = scroller_nav_geom(m, rep).x;
	Client *fc;
	wl_list_for_each(fc, &fstack, flink) {
		if (!scroller_on_tag(m, fc, tagnum))
			continue;
		if (abs(scroller_nav_geom(m, fc).x - colx) <= 4)
			return fc;
	}
	return rep;
}

// Pick the window on `target_tag` whose column aligns best horizontally with the
// reference window's column, and return that column's active window. Never
// returns `ref` itself.
static Client *scroller_aligned_client(Monitor *m, uint32_t target_tag,
									   Client *ref) {
	double refc = ref ? (scroller_nav_geom(m, ref).x +
						 scroller_nav_geom(m, ref).width / 2.0)
					  : (m->w.x + m->w.width / 2.0);

	Client *best = NULL;
	double bestd = 1e18;
	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (c == ref || !scroller_on_tag(m, c, target_tag))
			continue;
		struct wlr_box g = scroller_nav_geom(m, c);
		double d = fabs((g.x + g.width / 2.0) - refc);
		if (d < bestd) {
			bestd = d;
			best = c;
		}
	}
	return best ? scroller_column_focus(m, target_tag, best) : NULL;
}

// The window most recently focused on `tagnum`: the focus stack is ordered
// most-recent-first, so the first scroller window found there was the last one
// active on that workspace. Used when switching workspaces so we return to the
// window the user last had selected, not the same ordinal/column position.
static Client *scroller_recent_on_tag(Monitor *m, uint32_t tagnum) {
	Client *fc;
	wl_list_for_each(fc, &fstack, flink)
		if (scroller_on_tag(m, fc, tagnum))
			return fc;
	return NULL;
}

// Re-tile after a scroller change: in overview reflow the tag(s) so their real
// geometry is refreshed, then arrange (which runs the overview camera); in the
// normal view a plain arrange re-runs the scroller layout.
static void scroller_nav_rearrange(Monitor *m, uint32_t tag_a, uint32_t tag_b) {
	if (m->isoverview) {
		if (tag_a)
			overview_reflow_tag(m, 1u << (tag_a - 1), true);
		if (tag_b && tag_b != tag_a)
			overview_reflow_tag(m, 1u << (tag_b - 1), true);
	}
	arrange(m, false, false);
}

// Focus a window, mode-aware. focusclient() usually re-arranges (scroller in the
// normal view, the camera in overview), but it early-returns when the target is
// already the focused surface -- which happens when navigating from an empty
// workspace back to the one that still holds `sel`. In overview that would leave
// the camera parked on the empty workspace, so re-run the camera explicitly.
static void scroller_nav_focus(Monitor *m, Client *c) {
	if (!c)
		return;
	m->ov_focus_tag = 0; /* following a real window again */
	focusclient(c, 1);
	if (m->isoverview)
		arrange(m, false, false);
	if (config.warpcursor)
		warp_cursor(c);
}

// Go to `target` workspace, focusing `tc` there (or an empty workspace if tc is
// NULL). In overview this just moves focus/camera; in the normal view it changes
// the viewed tag.
static void scroller_nav_goto_workspace(Monitor *m, uint32_t target,
										Client *tc) {
	if (m->isoverview) {
		if (tc) {
			scroller_nav_focus(m, tc);
		} else {
			// Empty workspace: no window to focus, so pan the camera to it.
			m->ov_focus_tag = target;
			arrange(m, false, false);
		}
	} else {
		view(&(Arg){.ui = (1u << (target - 1)) & TAGMASK, .i = 0}, true);
		if (tc)
			focusclient(tc, 1);
		if (config.warpcursor && tc)
			warp_cursor(tc);
	}
}

int32_t scroller_focus_updown(const Arg *arg) {
	Monitor *m = selmon;
	if (!m)
		return 0;
	uint32_t tag = scroller_nav_tag(m);
	if (!scroller_nav_enabled(m, tag))
		return 0;

	int32_t dir = arg->i; /* UP or DOWN */
	Client *sel = m->sel;

	// Within the column first.
	if (sel && ISSCROLLTILED(sel) &&
		get_tags_first_tag_num(sel->tags) == tag) {
		struct ScrollerStackNode *node = scroller_node_at(sel, tag);
		if (node) {
			struct ScrollerStackNode *t =
				(dir == UP) ? node->prev_in_stack : node->next_in_stack;
			if (t && t->client) {
				scroller_nav_focus(m, t->client);
				return 0;
			}
		}
	}

	// At the column edge (or on an empty workspace): cross to the workspace
	// above/below.
	int32_t step = (dir == UP) ? -1 : 1;
	int32_t target = (int32_t)tag + step;
	if (target < 1 || target > (int32_t)LENGTH(tags))
		return 0;

	bool cur_occupied = get_tag_status(tag, m) != 0;
	// From an empty workspace you may only head back toward occupied ones.
	if (!cur_occupied && !scroller_occupied_in_dir(m, tag, step))
		return 0;

	// Switching workspaces returns to the window last active there (not the same
	// column/ordinal as the current workspace).
	Client *tc = get_tag_status(target, m)
					 ? scroller_recent_on_tag(m, (uint32_t)target)
					 : NULL;
	scroller_nav_goto_workspace(m, (uint32_t)target, tc);
	return 0;
}

// Swap two adjacent nodes within the same column, keeping the client list order
// (which drives layout) consistent. Tag-explicit, so it works in overview.
static void scroller_swap_in_column(Monitor *m, uint32_t tag,
									struct ScrollerStackNode *n1,
									struct ScrollerStackNode *n2) {
	client_swap_layout_properties(n1->client, n2->client);
	scroller_swap_nodes_in_same_stack(n1, n2);
	wl_list_swap(&n1->client->link, &n2->client->link);
	sync_scroller_state_to_clients(m, tag);
}

int32_t scroller_move_updown(const Arg *arg) {
	Monitor *m = selmon;
	if (!m)
		return 0;
	Client *sel = m->sel;
	if (!sel || !ISSCROLLTILED(sel))
		return 0;
	uint32_t tag = scroller_nav_tag(m);
	if (!scroller_nav_enabled(m, tag) ||
		get_tags_first_tag_num(sel->tags) != tag)
		return 0;

	int32_t dir = arg->i;
	struct ScrollerStackNode *node = scroller_node_at(sel, tag);

	// Multiple windows in the column and not at the edge -> swap in place.
	if (node) {
		struct ScrollerStackNode *t =
			(dir == UP) ? node->prev_in_stack : node->next_in_stack;
		if (t && t->client) {
			scroller_swap_in_column(m, tag, node, t);
			scroller_nav_rearrange(m, tag, 0);
			return 0;
		}
	}

	// Single window in a column, or the column's top/bottom window: move it to
	// the workspace above/below.
	int32_t step = (dir == UP) ? -1 : 1;
	int32_t target = (int32_t)tag + step;
	if (target < 1 || target > (int32_t)LENGTH(tags))
		return 0;

	// You can only push the *only* window on a workspace onto a workspace that
	// already has windows (never leave an empty workspace behind).
	bool sel_is_last = scroller_count_on_tag(m, tag) <= 1;
	bool target_occupied = get_tag_status(target, m) != 0;
	if (sel_is_last && !target_occupied)
		return 0;

	// Place it next to the horizontally-aligned column on the target workspace.
	Client *anchor =
		target_occupied ? scroller_aligned_client(m, (uint32_t)target, sel)
						: NULL;

	sel->tags = 1u << (target - 1);
	wl_list_remove(&sel->link);
	if (anchor && anchor != sel) {
		// Insert right after the aligned column's active window so it becomes a
		// neighbouring column at roughly the same horizontal position.
		wl_list_insert(&anchor->link, &sel->link);
	} else {
		wl_list_insert(clients.prev, &sel->link);
	}

	// Refresh both workspaces' real geometry (overview) and follow the window.
	if (m->isoverview) {
		overview_reflow_tag(m, 1u << (tag - 1), true);
		overview_reflow_tag(m, 1u << (target - 1), true);
	}
	scroller_nav_goto_workspace(m, (uint32_t)target, sel);
	// focusclient() skips its overview re-arrange when the moved window was
	// already the focused one (prevsel == sel). Without a camera pass the
	// reflowed REAL geometry stays on screen -- the window fills the monitor
	// as if the overview zoomed in -- so re-run the zoom-out camera here.
	if (m->isoverview)
		arrange(m, false, false);
	return 0;
}
