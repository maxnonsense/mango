import os

# 1. Overwrite overview.h entirely (proportional, zero-overlap, and horizontal centering layout)
c_code = """#ifndef OVERVIEW_H
#define OVERVIEW_H

#include <math.h>

void overview_scale(Monitor *m) {
	// Symmetrical to Niri, we use the stable tagset backup on the monitor to prevent any transient focus jumps!
	unsigned int active_tag = m->ovbk_current_tagset;
	if (m->sel) {
		active_tag = m->sel->oldtags; // Read stable backed-up tags
	}

	// Symmetrically convert active tagset to 0-based workspace index using native helper
	int focused_tag_idx = (int)get_tags_first_tag_num(active_tag) - 1;
	if (focused_tag_idx < 0) focused_tag_idx = 0;

	float cx = m->w.x + m->w.width / 2.0f;
	float cy = m->w.y + m->w.height / 2.0f;
	float alpha = 0.50f; // Zoom scale factor

	// Retrieve scaled gap values matching your config
	float gap_h = (float)config.gappih * alpha;

	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m)
			continue;
		if (c->isunglobal || client_is_x11_popup(c) || c->isfloating)
			continue;

		// Symmetrically convert client backed-up tags directly to 0-based workspace index using native helper
		int client_tag_idx = (int)get_tags_first_tag_num(c->oldtags) - 1;
		if (client_tag_idx < 0) client_tag_idx = 0;

		// Find the active focused client on this workspace to use as our horizontal centering anchor!
		Client *sel_c = NULL;
		Client *tc;
		wl_list_for_each(tc, &clients, link) {
			if (tc->mon != m || tc->isunglobal || client_is_x11_popup(tc) || tc->isfloating)
				continue;
			if (tc->tags & (1 << client_tag_idx)) {
				if (tc == m->sel || !sel_c) {
					sel_c = tc;
				}
			}
		}

		// Calculate horizontal offset to center the focused window of this workspace
		float x_offset = 0.0f;
		if (sel_c) {
			float sel_x = sel_c->overview_backup_geom.x;
			float sel_w = sel_c->overview_backup_geom.width;
			x_offset = cx - (sel_x + sel_w / 2.0f);
		}

		// Calculate workspace offset. Symmetrical to your 768px laptop screen, we use a 1.15f multiplier
		// to ensure a beautiful 56px vertical gap, keeping all adjacent workspaces visible!
		int workspace_offset = client_tag_idx - focused_tag_idx;
		float y_offset = (float)workspace_offset * m->w.height * 1.15f;

		// Read original unscaled coordinates. Applying x_offset centers each row horizontally
		// on its focused window, and applying y_offset stacks them vertically!
		float w = c->overview_backup_geom.width;
		float h = c->overview_backup_geom.height;
		float x = c->overview_backup_geom.x + x_offset;
		float y = c->overview_backup_geom.y + y_offset;

		if (w <= 0 || h <= 0) {
			w = 100.0f;
			h = 100.0f;
		}

		float w_scaled = w * alpha;
		float h_scaled = h * alpha;
		float x_scaled = cx + (x - cx) * alpha;
		float y_scaled = cy + (y - cy) * alpha;

		struct wlr_box box = {
			.x = (int)(x_scaled + 0.5f),
			.y = (int)(y_scaled + 0.5f),
			.width = (int)(w_scaled + 0.5f),
			.height = (int)(h_scaled + 0.5f)
		};

		client_tile_resize(c, box, 0);

		// Symmetrically enable and render every window across all workspaces inside the overview!
		wlr_scene_node_set_enabled(&c->scene->node, true);
		wlr_scene_node_set_enabled(&c->scene_surface->node, true);
	}
}

void overview_resize(Monitor *m) {
	// Map both overview modes to our Niri vertical stack layout
	overview_scale(m);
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

			char label_text[2] = {c_char, 0}; // Use standard C null-terminator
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
				c->jump_char = 0; // Use standard C null-terminator
				wlr_scene_node_set_enabled(
					&c->jump_label_node->scene_buffer->node, false);
			}
		}
	}
	m->is_jump_mode = 0;
}

void overview(Monitor *m) {
	if (config.ov_no_resize) {
		overview_scale(m);
	} else {
		overview_resize(m);
	}

	if (m->is_jump_mode) {
		create_jump_hints(m);
	}
}

#endif /* OVERVIEW_H */
"""

filepath_h = "src/layout/overview.h"
with open(filepath_h, "w", encoding="utf-8") as f:
    f.write(c_code)
print(f"Patched {filepath_h}")

# 2. Patch mango.c using stable line-bounds analysis
filepath_c = "src/mango.c"
if os.path.exists(filepath_c):
    with open(filepath_c, "r", encoding="utf-8") as f:
        lines = f.readlines()
    
    patched_c = False
    for i, line in enumerate(lines):
        if "void overview_backup(Client *c) {" in line and 6660 <= i <= 6680:
            # Symmetrical: clean single-backslash strings write literal newlines/tabs
            lines[i] = "void overview_backup(Client *c) {\n\tc->oldtags = c->tags;\n"
            patched_c = True
            break
            
    if patched_c:
        with open(filepath_c, "w", encoding="utf-8") as f:
            f.writelines(lines)
        print(f"Successfully patched {filepath_c} (c->oldtags backup)!")
    else:
        print(f"Error: Could not find target pattern in {filepath_c}")

# 3. Patch bind_define.h using stable line-bounds analysis
filepath_bind = "src/dispatch/bind_define.h"
if os.path.exists(filepath_bind):
    with open(filepath_bind, "r", encoding="utf-8") as f:
        lines = f.readlines()
        
    patched_bind = False
    for i, line in enumerate(lines):
        if "client_surface(c)->mapped" in line and 1885 <= i <= 1905:
            lines[i] = line.replace("client_surface(c)->mapped", "c->tags != 0")
            patched_bind = True
            break
            
    if patched_bind:
        with open(filepath_bind, "w", encoding="utf-8") as f:
            f.writelines(lines)
        print(f"Successfully patched {filepath_bind} (unmapped workspace windows)!")
    else:
        print(f"Error: Could not find target pattern in {filepath_bind}")

# 4. Patch src/animation/client.h to bypass safety clamping in overview
filepath_anim = "src/animation/client.h"
if os.path.exists(filepath_anim):
    with open(filepath_anim, "r", encoding="utf-8") as f:
        lines = f.readlines()
        
    patched_anim = False
    for i, line in enumerate(lines):
        if "is_scroller_layout(c->mon) && (!c->isfloating || c == grabc)" in line and 1330 <= i <= 1345:
            lines[i] = line.replace(
                "is_scroller_layout(c->mon) && (!c->isfloating || c == grabc)",
                "c->mon->isoverview || (is_scroller_layout(c->mon) && (!c->isfloating || c == grabc))"
            )
            patched_anim = True
            break
            
    if patched_anim:
        with open(filepath_anim, "w", encoding="utf-8") as f:
            f.writelines(lines)
        print(f"Successfully patched {filepath_anim} (bypassed safety clamping)!")
    else:
        print(f"Error: Could not find target pattern in {filepath_anim}")

# 5. Patch src/animation/tag.h to prevent workspace hiding in overview
filepath_tag = "src/animation/tag.h"
if os.path.exists(filepath_tag):
    with open(filepath_tag, "r", encoding="utf-8") as f:
        lines = f.readlines()
        
    patched_tag = False
    for i, line in enumerate(lines):
        if "void set_arrange_hidden(Monitor *m, Client *c, bool want_animation) {" in line and 105 <= i <= 125:
            lines[i] = "void set_arrange_hidden(Monitor *m, Client *c, bool want_animation) {\n\tif (m->isoverview) return;\n"
            patched_tag = True
            break
            
    if patched_tag:
        with open(filepath_tag, "w", encoding="utf-8") as f:
            f.writelines(lines)
        print(f"Successfully patched {filepath_tag} (prevented workspace hiding in overview)!")
    else:
        print(f"Error: Could not find target pattern in {filepath_tag}")
