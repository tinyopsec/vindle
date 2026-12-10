/* Here be a small dragon.
 * Not as large as the monster 
 * in src/vindle.c
 * but you get the idea */

#include "parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/inotify.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
#include <wayland-server-core.h>

/* Lua */
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>

/* wlroots */
#include <wlr/util/log.h>
#include <wlr/types/wlr_keyboard.h>
#include <libinput.h>

/* Forward declarations from src/vindle.c  */
extern struct wl_list mons;   
extern struct wl_list clients; 
void arrange(void *m);       

/* Internal watcher state */

typedef struct {
	int                  inotify_fd;
	int                  watch_fd;
	int                  watch_fd2;
	char                 path[1024];
	char                 base[256];
	char                 base2[256];
	config_reload_cb     cb;
	void                *userdata;
	struct wl_event_source *event_src;
	struct wl_event_source *timer_src;
} WatchState;

/* Helpers */

static void
lua_log_error(lua_State *L, const char *context)
{
	const char *msg = lua_tostring(L, -1);

	fprintf(stderr, "vindle config [%s]: %s\n",
	        context, msg ? msg : "(non-string Lua error)");
	lua_pop(L, 1);
}

/* Get a string field from the table at the top of the stack
 * Writes into buf and returns false and leaves buf untouched on failure
 */

static bool
lua_get_string(lua_State *L, const char *key, char *buf, size_t bufsz)
{
	lua_getfield(L, -1, key);
	bool ok = lua_isstring(L, -1);
	if (ok && bufsz) {
		const char *src = lua_tostring(L, -1);

		if (strlen(src) >= bufsz)
			fprintf(stderr, "vindle config: value for '%s' too long, truncating\n", key);
		strncpy(buf, src, bufsz - 1);
		buf[bufsz - 1] = '\0';
	}
	lua_pop(L, 1);
	return ok;
}

/* Get an integer field. It falls back to `def` if missing or wrong type */

static int
lua_get_int(lua_State *L, const char *key, int def)
{
	lua_getfield(L, -1, key);
	int val = lua_isnumber(L, -1) ? (int)lua_tointeger(L, -1) : def;
	lua_pop(L, 1);
	return val;
}

static double
lua_get_double(lua_State *L, const char *key, double def)
{
	lua_getfield(L, -1, key);
	double val = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : def;
	lua_pop(L, 1);
	return val;
}

static bool
lua_get_bool(lua_State *L, const char *key, bool def)
{
	lua_getfield(L, -1, key);
	bool val = lua_isboolean(L, -1) ? lua_toboolean(L, -1) : def;
	lua_pop(L, 1);
	return val;
}

static void
parse_color_hex(uint32_t hex, float out[4])
{
	out[0] = ((hex >> 24) & 0xFF) / 255.0f;
	out[1] = ((hex >> 16) & 0xFF) / 255.0f;
	out[2] = ((hex >>  8) & 0xFF) / 255.0f;
	out[3] = ( hex        & 0xFF) / 255.0f;
}

static void
lua_get_color(lua_State *L, const char *key, float out[4],
              float r, float g, float b, float a)
{
	lua_getfield(L, -1, key);
	if (lua_isnumber(L, -1))
		parse_color_hex((uint32_t)lua_tointeger(L, -1), out);
	else {
		out[0] = r; out[1] = g; out[2] = b; out[3] = a;
	}
	lua_pop(L, 1);
}

/* Returns -1 on unknown names so callers can skip the whole bind
 * instead of installing it with the modifier silently dropped. */
static int
parse_modifier(const char *name)
{
	if (!strcmp(name, "shift")) return WLR_MODIFIER_SHIFT;
	if (!strcmp(name, "ctrl"))  return WLR_MODIFIER_CTRL;
	if (!strcmp(name, "alt"))   return WLR_MODIFIER_ALT;
	if (!strcmp(name, "logo"))  return WLR_MODIFIER_LOGO;
	if (!strcmp(name, "mod2"))  return WLR_MODIFIER_MOD2;
	if (!strcmp(name, "mod3"))  return WLR_MODIFIER_MOD3;
	if (!strcmp(name, "mod5"))  return WLR_MODIFIER_MOD5;
	fprintf(stderr, "vindle config: unknown modifier '%s'\n", name);
	return -1;
}

/* Pixel values far outside a screen only poison signed geometry
 * downstream, so clamp at read time. */
static unsigned int
clamp_px(int v)
{
	return v < 0 ? 0 : v > 1024 ? 1024 : (unsigned int)v;
}

/* Warn about keys the parser does not read. Catches typos like
 * border_px instead of inner_border_px. Table must be on top. */
static void
warn_unknown_keys(lua_State *L, const char *section,
		const char *const *known, size_t nknown)
{
	int t = lua_absindex(L, -1);
	lua_pushnil(L);
	while (lua_next(L, t) != 0) {
		if (lua_type(L, -2) == LUA_TSTRING) {
			const char *key = lua_tostring(L, -2);
			size_t i;
			for (i = 0; i < nknown; i++)
				if (!strcmp(key, known[i]))
					break;
			if (i == nknown)
				fprintf(stderr, "vindle config: unknown key '%s' in '%s', ignoring\n",
				        key, section);
		}
		lua_pop(L, 1);
	}
}

static const char *const appearance_keys[] = {
	"inner_border_px", "outer_border_px", "gaps", "smart_gaps",
	"root_color", "inner_border_color", "outer_border_color",
	"inner_focus_color", "outer_focus_color",
	"inner_urgent_color", "outer_urgent_color", "fullscreen_bg",
};

static const char *const input_keys[] = {
	"repeat_rate", "repeat_delay", "tap_to_click", "tap_and_drag",
	"drag_lock", "natural_scrolling", "disable_while_typing",
	"left_handed", "middle_button_emulation", "accel_speed",
	"layout", "variant", "options", "scroll_method", "accel_profile",
	"click_method", "send_events_mode", "tap_button_map",
};

static const char *const rule_keys[] = {
	"app_id", "title", "tags", "floating", "monitor",
};

static const char *const monitor_keys[] = {
	"name", "mfact", "nmaster", "scale", "x", "y", "transform", "layout",
};

static const char *const bind_keys[] = {
	"mods", "key", "action", "args",
};

static const char *const button_keys[] = {
	"mods", "button", "action", "args",
};

static const char *const animations_keys[] = {
	"enabled", "duration_move", "duration_open", "duration_close",
	"duration_tag", "open_type", "close_type", "tag_slide",
	"fade_in", "fade_out", "curve",
};

static int
parse_anim_type(lua_State *L, const char *key, int def)
{
	char scratch[CFG_MAX_STRLEN] = {0};
	lua_get_string(L, key, scratch, sizeof(scratch));
	if      (!strcmp(scratch, "none"))  return CFG_ANIM_NONE;
	else if (!strcmp(scratch, "slide")) return CFG_ANIM_SLIDE;
	else if (!strcmp(scratch, "zoom"))  return CFG_ANIM_ZOOM;
	else if (!strcmp(scratch, "fade"))  return CFG_ANIM_FADE;
	return def;
}

static const char *const toplevel_keys[] = {
	"sloppy_focus", "bypass_surface_visibility", "log_level",
	"appearance", "input", "rules", "monitors",
	"keybinds", "buttons", "autostart", "animations",
};

/* __newindex guard on _G: warns on unknown top-level keys at assignment
 * time, then really assigns (rawset). Only fires for absent keys, so
 * stdlib is unaffected. */
static int
toplevel_guard(lua_State *L)
{
	if (lua_type(L, 2) == LUA_TSTRING) {
		const char *key = lua_tostring(L, 2);
		size_t i, n = sizeof(toplevel_keys) / sizeof(toplevel_keys[0]);
		for (i = 0; i < n; i++)
			if (!strcmp(key, toplevel_keys[i]))
				break;
		if (i == n)
			fprintf(stderr, "vindle config: unknown top-level key '%s'\n", key);
	}
	lua_rawset(L, 1);
	return 0;
}

/* Section parsers */

static void
parse_appearance(lua_State *L, CfgAppearance *a)
{
	lua_getglobal(L, "appearance");
	if (!lua_istable(L, -1)) {
		fprintf(stderr, "vindle config: 'appearance' table missing\n");
		lua_pop(L, 1);
		/* defaults */
		a->inner_border_px = 1;
		a->outer_border_px = 1;
		a->gaps       = 10;
		a->smart_gaps = false;
		parse_color_hex(0x222222ff, a->root_color);
		parse_color_hex(0x00000000, a->inner_border_color);
		parse_color_hex(0x00000000, a->outer_border_color);
		parse_color_hex(0xe8e8e8ff, a->inner_focus_color);
		parse_color_hex(0xe8e8e8ff, a->outer_focus_color);
		parse_color_hex(0xff0000ff, a->inner_urgent_color);
		parse_color_hex(0xff0000ff, a->outer_urgent_color);
		a->fullscreen_bg[3] = 1.0f;
		return;
	}

	a->inner_border_px = clamp_px(lua_get_int(L, "inner_border_px", 1));
	a->outer_border_px = clamp_px(lua_get_int(L, "outer_border_px", 1));
	a->gaps       = clamp_px(lua_get_int(L, "gaps",       10));
	a->smart_gaps = lua_get_bool(L, "smart_gaps", false);

	lua_get_color(L, "root_color",          a->root_color,          0.133f,0.133f,0.133f,1.f);
	lua_get_color(L, "inner_border_color",  a->inner_border_color,  0.f,0.f,0.f,0.f);
	lua_get_color(L, "outer_border_color",  a->outer_border_color,  0.f,0.f,0.f,0.f);
	lua_get_color(L, "inner_focus_color",   a->inner_focus_color,   0.91f,0.91f,0.91f,1.f);
	lua_get_color(L, "outer_focus_color",   a->outer_focus_color,   0.91f,0.91f,0.91f,1.f);
	lua_get_color(L, "inner_urgent_color",  a->inner_urgent_color,  1.f,0.f,0.f,1.f);
	lua_get_color(L, "outer_urgent_color",  a->outer_urgent_color,  1.f,0.f,0.f,1.f);

	lua_getfield(L, -1, "fullscreen_bg");
	if (lua_isnumber(L, -1))
		parse_color_hex((uint32_t)lua_tointeger(L, -1), a->fullscreen_bg);
	else {
		a->fullscreen_bg[0] = 0.f;
		a->fullscreen_bg[1] = 0.f;
		a->fullscreen_bg[2] = 0.f;
		a->fullscreen_bg[3] = 1.f;
	}
	lua_pop(L, 1);

	warn_unknown_keys(L, "appearance", appearance_keys,
	                  sizeof(appearance_keys) / sizeof(appearance_keys[0]));
	lua_pop(L, 1); /* pop appearance table */
}

static void
parse_input(lua_State *L, CfgInput *inp)
{
	lua_getglobal(L, "input");
	if (!lua_istable(L, -1)) {
		fprintf(stderr, "vindle config: 'input' table missing, "
		        "using defaults. You'll feel the repeat delay.\n");
		lua_pop(L, 1);
		inp->repeat_rate  = 50;
		inp->repeat_delay = 150;
		inp->tap_to_click = true;
		inp->tap_and_drag = true;
		inp->drag_lock    = true;
		inp->disable_while_typing = true;
		inp->scroll_method  = LIBINPUT_CONFIG_SCROLL_2FG;
		inp->click_method   = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;
		inp->send_events_mode = LIBINPUT_CONFIG_SEND_EVENTS_ENABLED;
		inp->accel_profile = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
		inp->tap_button_map = LIBINPUT_CONFIG_TAP_MAP_LRM;
		inp->layout[0] = '\0';
		inp->variant[0] = '\0';
		inp->options[0] = '\0';
		return;
	}

	inp->repeat_rate            = lua_get_int (L, "repeat_rate",            50);
	inp->repeat_delay           = lua_get_int (L, "repeat_delay",           150);
	inp->tap_to_click           = lua_get_bool(L, "tap_to_click",           true);
	inp->tap_and_drag           = lua_get_bool(L, "tap_and_drag",           true);
	inp->drag_lock              = lua_get_bool(L, "drag_lock",              true);
	inp->natural_scrolling      = lua_get_bool(L, "natural_scrolling",      false);
	inp->disable_while_typing   = lua_get_bool(L, "disable_while_typing",   true);
	inp->left_handed            = lua_get_bool(L, "left_handed",            false);
	inp->middle_button_emulation= lua_get_bool(L, "middle_button_emulation",false);
	inp->accel_speed            = lua_get_double(L, "accel_speed",          0.0);

	/* XKB layout: layout/variant/options strings, e.g. layout="us,ru",
	 * options="grp:alt_shift_toggle". Missing/empty = XKB default. */
	if (!lua_get_string(L, "layout", inp->layout, sizeof(inp->layout)))
		inp->layout[0] = '\0';
	if (!lua_get_string(L, "variant", inp->variant, sizeof(inp->variant)))
		inp->variant[0] = '\0';
	if (!lua_get_string(L, "options", inp->options, sizeof(inp->options)))
		inp->options[0] = '\0';

	char scratch[CFG_MAX_STRLEN] = {0};

	scratch[0] = '\0';
	lua_get_string(L, "scroll_method", scratch, sizeof(scratch));
	if      (!strcmp(scratch, "2fg"))    inp->scroll_method = LIBINPUT_CONFIG_SCROLL_2FG;
	else if (!strcmp(scratch, "edge"))   inp->scroll_method = LIBINPUT_CONFIG_SCROLL_EDGE;
	else if (!strcmp(scratch, "button")) inp->scroll_method = LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN;
	else                                 inp->scroll_method = LIBINPUT_CONFIG_SCROLL_2FG;

	scratch[0] = '\0';
	lua_get_string(L, "accel_profile", scratch, sizeof(scratch));
	if (!strcmp(scratch, "flat"))        inp->accel_profile = LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT;
	else                                 inp->accel_profile = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;

	scratch[0] = '\0';
	lua_get_string(L, "click_method", scratch, sizeof(scratch));
	if      (!strcmp(scratch, "clickfinger"))   inp->click_method = LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER;
	else if (!strcmp(scratch, "button_areas"))  inp->click_method = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;
	else                                        inp->click_method = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;

	scratch[0] = '\0';
	lua_get_string(L, "send_events_mode", scratch, sizeof(scratch));
	if      (!strcmp(scratch, "disabled"))             inp->send_events_mode = LIBINPUT_CONFIG_SEND_EVENTS_DISABLED;
	else if (!strcmp(scratch, "disabled_on_external")) inp->send_events_mode = LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE;
	else                                               inp->send_events_mode = LIBINPUT_CONFIG_SEND_EVENTS_ENABLED;

	scratch[0] = '\0';
	lua_get_string(L, "tap_button_map", scratch, sizeof(scratch));
	if (!strcmp(scratch, "lmr")) inp->tap_button_map = LIBINPUT_CONFIG_TAP_MAP_LMR;
	else                         inp->tap_button_map = LIBINPUT_CONFIG_TAP_MAP_LRM;

	warn_unknown_keys(L, "input", input_keys,
	                  sizeof(input_keys) / sizeof(input_keys[0]));
	lua_pop(L, 1);
}

static void
parse_rules(lua_State *L, Config *cfg)
{
	lua_getglobal(L, "rules");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return;
	}

	cfg->nrules = 0;
	int n = (int)lua_rawlen(L, -1);
	for (int i = 1; i <= n && cfg->nrules < CFG_MAX_RULES; i++) {
		lua_rawgeti(L, -1, i);
		if (!lua_istable(L, -1)) { lua_pop(L, 1); continue; }

		CfgRule *r = &cfg->rules[cfg->nrules++];
		memset(r, 0, sizeof(*r));
		lua_get_string(L, "app_id", r->app_id, sizeof(r->app_id));
		lua_get_string(L, "title",  r->title,  sizeof(r->title));
		r->tags     = (uint32_t)lua_get_int(L, "tags",     0);
		r->floating = lua_get_bool(L, "floating", false);
		r->monitor  = lua_get_int(L, "monitor", -1);
		warn_unknown_keys(L, "rules[]", rule_keys,
		                  sizeof(rule_keys) / sizeof(rule_keys[0]));

		lua_pop(L, 1);
	}
	if (n > CFG_MAX_RULES)
		fprintf(stderr, "vindle config: too many rules, keeping first %d\n", CFG_MAX_RULES);
	lua_pop(L, 1);
}

static void
parse_monitors(lua_State *L, Config *cfg)
{
	lua_getglobal(L, "monitors");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		cfg->nmonitors = 1;
		CfgMonitorRule *m = &cfg->monitors[0];
		memset(m, 0, sizeof(*m));
		m->mfact   = 0.55f;
		m->nmaster = 1;
		m->scale   = 1.0f;
		strcpy(m->layout, "dwindle");
		m->x = m->y = -1;
		return;
	}

	cfg->nmonitors = 0;
	int n = (int)lua_rawlen(L, -1);
	for (int i = 1; i <= n && cfg->nmonitors < CFG_MAX_MONITORS; i++) {
		lua_rawgeti(L, -1, i);
		if (!lua_istable(L, -1)) { lua_pop(L, 1); continue; }

		CfgMonitorRule *m = &cfg->monitors[cfg->nmonitors++];
		memset(m, 0, sizeof(*m));

		lua_getfield(L, -1, "name");
		if (lua_isstring(L, -1)) {
			strncpy(m->name, lua_tostring(L, -1), sizeof(m->name)-1);
			m->name[sizeof(m->name)-1] = '\0';
		}
		lua_pop(L, 1);

		m->mfact   = (float)lua_get_double(L, "mfact",   0.55);
		m->nmaster =        lua_get_int   (L, "nmaster", 1);
		m->scale   = (float)lua_get_double(L, "scale",   1.0);
		m->x       =        lua_get_int   (L, "x",       -1);
		m->y       =        lua_get_int   (L, "y",       -1);
		m->transform =      lua_get_int   (L, "transform", 0);
		/* NaN slips past every downstream clamp comparison. */
		if (!isfinite(m->mfact))
			m->mfact = 0.55f;
		if (!isfinite(m->scale) || m->scale <= 0.0f)
			m->scale = 1.0f;
		if (m->transform < 0 || m->transform > 7)
			m->transform = 0;
		lua_get_string(L, "layout", m->layout, sizeof(m->layout));
		if (!m->layout[0]) strcpy(m->layout, "dwindle");
		warn_unknown_keys(L, "monitors[]", monitor_keys,
		                  sizeof(monitor_keys) / sizeof(monitor_keys[0]));

		lua_pop(L, 1);
	}
	if (n > CFG_MAX_MONITORS)
		fprintf(stderr, "vindle config: too many monitors, keeping first %d\n", CFG_MAX_MONITORS);
	lua_pop(L, 1);
}

static void
parse_keybinds(lua_State *L, Config *cfg)
{
	lua_getglobal(L, "keybinds");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return;
	}

	cfg->nkeybinds = 0;

	int n = (int)lua_rawlen(L, -1);
	for (int i = 1; i <= n && cfg->nkeybinds < CFG_MAX_KEYBINDS; i++) {
		lua_rawgeti(L, -1, i);
		if (!lua_istable(L, -1)) { lua_pop(L, 1); continue; }

		CfgKeybind *kb = &cfg->keybinds[cfg->nkeybinds];
		memset(kb, 0, sizeof(*kb));

		/* mods: array of strings */
		kb->mods = 0;
		int badmods = 0;
		lua_getfield(L, -1, "mods");
		if (!lua_istable(L, -1))
			badmods = 1;
		if (lua_istable(L, -1)) {
			int nm = (int)lua_rawlen(L, -1);
			for (int m = 1; m <= nm; m++) {
				lua_rawgeti(L, -1, m);
				if (lua_isstring(L, -1)) {
					int mod = parse_modifier(lua_tostring(L, -1));
					if (mod < 0)
						badmods = 1;
					else
						kb->mods |= (uint32_t)mod;
				} else
					badmods = 1;
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);
		if (badmods) {
			fprintf(stderr, "vindle config: bad mods, skipping bind\n");
			lua_pop(L, 1); /* keybind entry table */
			continue;
		}

		/* key: string keysym name, e.g. "q", "Return", "XF86AudioMute" */
		char keyname[CFG_MAX_STRLEN] = {0};
		lua_get_string(L, "key", keyname, sizeof(keyname));
		kb->key = xkb_keysym_from_name(keyname, XKB_KEYSYM_CASE_INSENSITIVE);
		if (kb->key == XKB_KEY_NoSymbol) {
			fprintf(stderr, "vindle config: unknown key '%s', skipping bind\n",
			        keyname);
			lua_pop(L, 1); /* keybind entry table */
			continue;
		}

		lua_get_string(L, "action", kb->action, sizeof(kb->action));

		/* args: optional array of strings */
		kb->nargs = 0;
		lua_getfield(L, -1, "args");
		if (lua_istable(L, -1)) {
			int na = (int)lua_rawlen(L, -1);
			for (int a = 1; a <= na && kb->nargs < CFG_MAX_ARGS; a++) {
				lua_rawgeti(L, -1, a);
				if (lua_isstring(L, -1)) {
					strncpy(kb->args[kb->nargs],
					        lua_tostring(L, -1),
					        CFG_MAX_STRLEN - 1);
					kb->args[kb->nargs][CFG_MAX_STRLEN - 1] = '\0';
					kb->nargs++;
				}
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1); /* args */

		if (!strcmp(kb->action, "spawn") && kb->nargs == 0) {
			fprintf(stderr, "vindle config: spawn without command, skipping bind\n");
			lua_pop(L, 1); /* keybind entry table */
			continue;
		}
		warn_unknown_keys(L, "keybinds[]", bind_keys,
		                  sizeof(bind_keys) / sizeof(bind_keys[0]));
		cfg->nkeybinds++;
		lua_pop(L, 1); /* keybind entry */
	}
	if (n > CFG_MAX_KEYBINDS)
		fprintf(stderr, "vindle config: too many keybinds, keeping first %d\n", CFG_MAX_KEYBINDS);

	lua_pop(L, 1); /* keybinds table */
}

static void
parse_buttons(lua_State *L, Config *cfg)
{
	lua_getglobal(L, "buttons");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return;
	}

	cfg->nbuttons = 0;
	int n = (int)lua_rawlen(L, -1);
	for (int i = 1; i <= n && cfg->nbuttons < CFG_MAX_KEYBINDS; i++) {
		lua_rawgeti(L, -1, i);
		if (!lua_istable(L, -1)) { lua_pop(L, 1); continue; }

		CfgButton *b = &cfg->buttons[cfg->nbuttons];
		memset(b, 0, sizeof(*b));

		b->mods = 0;
		int badmods = 0;
		lua_getfield(L, -1, "mods");
		if (!lua_istable(L, -1))
			badmods = 1;
		if (lua_istable(L, -1)) {
			int nm = (int)lua_rawlen(L, -1);
			for (int m = 1; m <= nm; m++) {
				lua_rawgeti(L, -1, m);
				if (lua_isstring(L, -1)) {
					int mod = parse_modifier(lua_tostring(L, -1));
					if (mod < 0)
						badmods = 1;
					else
						b->mods |= (uint32_t)mod;
				} else
					badmods = 1;
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);
		if (badmods) {
			fprintf(stderr, "vindle config: bad mods, skipping button\n");
			lua_pop(L, 1); /* button entry table */
			continue;
		}

		char btnname[CFG_MAX_STRLEN] = {0};
		lua_get_string(L, "button", btnname, sizeof(btnname));
		if      (!strcmp(btnname, "left"))   b->button = BTN_LEFT;
		else if (!strcmp(btnname, "right"))  b->button = BTN_RIGHT;
		else if (!strcmp(btnname, "middle")) b->button = BTN_MIDDLE;
		else {
			char *end = NULL;
			long v = strtol(btnname, &end, 10);

			if (end == btnname || *end != '\0' || v <= 0 || v > INT_MAX) {
				fprintf(stderr, "vindle config: unknown button '%s', skipping button\n", btnname);
				lua_pop(L, 1); /* button entry table */
				continue;
			}
			b->button = (uint32_t)v;
		}

		lua_get_string(L, "action", b->action, sizeof(b->action));

		b->nargs = 0;
		lua_getfield(L, -1, "args");
		if (lua_istable(L, -1)) {
			int na = (int)lua_rawlen(L, -1);
			for (int a = 1; a <= na && b->nargs < CFG_MAX_ARGS; a++) {
				lua_rawgeti(L, -1, a);
				if (lua_isstring(L, -1)) {
					strncpy(b->args[b->nargs],
					        lua_tostring(L, -1),
					        CFG_MAX_STRLEN - 1);
					b->args[b->nargs][CFG_MAX_STRLEN - 1] = '\0';
					b->nargs++;
				}
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1); /* args */

		if (!strcmp(b->action, "spawn") && b->nargs == 0) {
			fprintf(stderr, "vindle config: spawn without command, skipping button\n");
			lua_pop(L, 1); /* button entry table */
			continue;
		}
		warn_unknown_keys(L, "buttons[]", button_keys,
		                  sizeof(button_keys) / sizeof(button_keys[0]));
		cfg->nbuttons++;
		lua_pop(L, 1);
	}
	if (n > CFG_MAX_KEYBINDS)
		fprintf(stderr, "vindle config: too many buttons, keeping first %d\n", CFG_MAX_KEYBINDS);
	lua_pop(L, 1);
}

static void
parse_autostart(lua_State *L, Config *cfg)
{
	lua_getglobal(L, "autostart");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return;
	}

	cfg->nautostart = 0;
	int n = (int)lua_rawlen(L, -1);
	for (int i = 1; i <= n && cfg->nautostart < CFG_MAX_AUTOSTART; i++) {
		lua_rawgeti(L, -1, i);
		if (!lua_isstring(L, -1)) {
			lua_pop(L, 1);
			continue;
		}
		if (strlen(lua_tostring(L, -1)) >= CFG_MAX_AUTOSTART_CMD)
			fprintf(stderr, "vindle config: autostart command too long, truncating\n");
		strncpy(cfg->autostart[cfg->nautostart].cmd,
		        lua_tostring(L, -1),
		        CFG_MAX_AUTOSTART_CMD - 1);
		cfg->autostart[cfg->nautostart].cmd[CFG_MAX_AUTOSTART_CMD - 1] = '\0';
		cfg->nautostart++;
		lua_pop(L, 1);
	}
	if (n > CFG_MAX_AUTOSTART)
		fprintf(stderr, "vindle config: too many autostart commands, keeping first %d\n", CFG_MAX_AUTOSTART);
	lua_pop(L, 1);
}

static void
parse_animations(lua_State *L, CfgAnimations *a)
{
	/* Fast, calm defaults when the section is absent. */
	a->enabled        = 1;
	a->duration_move  = 260;
	a->duration_open  = 220;
	a->duration_close = 220;
	a->duration_tag   = 220;
	a->open_type      = CFG_ANIM_SLIDE;
	a->close_type     = CFG_ANIM_SLIDE;
	a->tag_vertical   = 0;
	a->fade_in        = 1;
	a->fade_out       = 1;
	a->curve[0] = 0.3f; a->curve[1] = 0.5f;
	a->curve[2] = 0.4f; a->curve[3] = 1.0f;

	lua_getglobal(L, "animations");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return;
	}

	a->enabled        = lua_get_bool(L, "enabled", a->enabled);
	a->duration_move  = lua_get_int (L, "duration_move",  a->duration_move);
	a->duration_open  = lua_get_int (L, "duration_open",  a->duration_open);
	a->duration_close = lua_get_int (L, "duration_close", a->duration_close);
	a->duration_tag   = lua_get_int (L, "duration_tag",   a->duration_tag);
	a->open_type      = parse_anim_type(L, "open_type",  a->open_type);
	a->close_type     = parse_anim_type(L, "close_type", a->close_type);
	a->fade_in        = lua_get_bool(L, "fade_in",  a->fade_in);
	a->fade_out       = lua_get_bool(L, "fade_out", a->fade_out);
	{
		int *durs[] = { &a->duration_move, &a->duration_open,
		                &a->duration_close, &a->duration_tag };
		size_t di;

		for (di = 0; di < sizeof(durs) / sizeof(durs[0]); di++) {
			if (*durs[di] < 0)
				*durs[di] = 0;
			if (*durs[di] > 10000)
				*durs[di] = 10000;
		}
	}

	char scratch[CFG_MAX_STRLEN] = {0};
	lua_get_string(L, "tag_slide", scratch, sizeof(scratch));
	if      (!strcmp(scratch, "vertical"))   a->tag_vertical = 1;
	else if (!strcmp(scratch, "horizontal")) a->tag_vertical = 0;

	lua_getfield(L, -1, "curve");
	if (lua_istable(L, -1)) {
		int n = (int)lua_rawlen(L, -1);
		if (n > 4)
			n = 4;
		for (int i = 0; i < n; i++) {
			lua_rawgeti(L, -1, i + 1);
			if (lua_isnumber(L, -1)) {
				double v = lua_tonumber(L, -1);

				/* Non-finite curve values poison every tween. */
				if (isfinite(v)) {
					if (i == 0 || i == 2)
						v = v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v;
					else
						v = v < -1.0 ? -1.0 : v > 2.0 ? 2.0 : v;
					a->curve[i] = (float)v;
				}
			}
			lua_pop(L, 1);
		}
	}
	lua_pop(L, 1);

	warn_unknown_keys(L, "animations", animations_keys,
	                  sizeof(animations_keys) / sizeof(animations_keys[0]));
	lua_pop(L, 1);
}

/* Public API */

char *
config_get_path(char *buf, size_t bufsz)
{
	const char *xdg = getenv("XDG_CONFIG_HOME");
	if (xdg && *xdg)
		snprintf(buf, bufsz, "%s/vindle/config.lua", xdg);
	else {
		const char *home = getenv("HOME");
		if (!home) home = "/root"; /* you're probably root, aren't you */
		snprintf(buf, bufsz, "%s/.config/vindle/config.lua", home);
	}
	return buf;
}

/* A config that loops forever must not wedge the event loop,
 * especially on reload where the fix cannot be reached. */
static struct timespec load_deadline;

static void
load_hook(lua_State *L, lua_Debug *ar)
{
	struct timespec now;

	(void)ar;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (now.tv_sec > load_deadline.tv_sec ||
	    (now.tv_sec == load_deadline.tv_sec &&
	     now.tv_nsec >= load_deadline.tv_nsec))
		luaL_error(L, "config load timed out");
}

/* Runs under pcall so a metamethod error during field reads fails
 * the load instead of panicking through the compositor. */
static int
parse_all(lua_State *L)
{
	Config *cfg = lua_touserdata(L, 1);

	lua_getglobal(L, "sloppy_focus");
	cfg->sloppyfocus = lua_isboolean(L, -1) ? lua_toboolean(L, -1) : true;
	lua_pop(L, 1);

	lua_getglobal(L, "bypass_surface_visibility");
	cfg->bypass_surface_visibility = lua_isboolean(L, -1)
	                                 ? lua_toboolean(L, -1) : false;
	lua_pop(L, 1);

	lua_getglobal(L, "log_level");
	if (lua_isstring(L, -1)) {
		const char *ll = lua_tostring(L, -1);
		if      (!strcmp(ll, "silent")) cfg->log_level = WLR_SILENT;
		else if (!strcmp(ll, "info"))   cfg->log_level = WLR_INFO;
		else if (!strcmp(ll, "debug"))  cfg->log_level = WLR_DEBUG;
		else                            cfg->log_level = WLR_ERROR;
	} else {
		cfg->log_level = WLR_ERROR;
	}
	lua_pop(L, 1);

	parse_appearance(L, &cfg->appearance);
	parse_input     (L, &cfg->input);
	parse_rules     (L, cfg);
	parse_monitors  (L, cfg);
	parse_keybinds  (L, cfg);
	parse_buttons   (L, cfg);
	parse_autostart (L, cfg);
	parse_animations(L, &cfg->animations);
	return 0;
}

int
config_load(const char *path, Config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));

	lua_State *L = luaL_newstate();
	if (!L) {
		fprintf(stderr, "vindle config: failed to create Lua state. "
		        "Truly rock bottom.\n");
		return -1;
	}
	luaL_openlibs(L);

	/* Warn on unknown top-level keys (typos). Fires only for new keys,
	 * stdlib is unaffected. Assignment still happens via rawset. */
	lua_pushglobaltable(L);
	lua_newtable(L);
	lua_pushcfunction(L, toplevel_guard);
	lua_setfield(L, -2, "__newindex");
	lua_setmetatable(L, -2);
	lua_pop(L, 1);

	clock_gettime(CLOCK_MONOTONIC, &load_deadline);
	load_deadline.tv_sec += 5;
	lua_sethook(L, load_hook, LUA_MASKCOUNT, 10000);
	if (luaL_dofile(L, path) != LUA_OK) {
		lua_log_error(L, "load");
		lua_close(L);
		return -1;
	}

	lua_pushcfunction(L, parse_all);
	lua_pushlightuserdata(L, cfg);
	if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
		lua_log_error(L, "load");
		lua_close(L);
		return -1;
	}
	lua_sethook(L, NULL, 0, 0);

	lua_close(L);
	return 0;
}

/* Apply functions */

void
config_apply_appearance(const Config *cfg)
{
	(void)cfg;
}

void
config_apply_input(const Config *cfg)
{
	(void)cfg;
}

void
config_apply_keybinds(const Config *cfg)
{
	(void)cfg;
}

void
config_autostart_run(const Config *cfg)
{
	if (cfg->nautostart == 0)
		return;

	pid_t pid = fork();
	if (pid < 0) {
		perror("vindle autostart: fork");
		return;
	}
	if (pid != 0)
		return; /* compositor continues (sequencer runs in child) */

	/* The sequencer child resets any inherited signal handlers and becomes
	 * a new session so the compositor's SIGCHLD handling doesn't
	 * interfere with our waitpid calls. */
	signal(SIGCHLD, SIG_DFL);
	setsid();

	for (int i = 0; i < cfg->nautostart; i++) {
		const char *cmd = cfg->autostart[i].cmd;

		pid_t cpid = fork();
		if (cpid < 0) {
			fprintf(stderr, "vindle autostart: fork for '%s': %s\n",
			        cmd, strerror(errno));
			continue;
		}
		if (cpid == 0) {
			execl("/bin/sh", "sh", "-c", cmd, NULL);
			fprintf(stderr, "vindle autostart: exec '%s': %s\n",
			        cmd, strerror(errno));
			_exit(1);
		}

		/* wait a second because one shotters will fly past, but
		 * daemon processes (some, like swaybg) won't because of 
		 * daemon black magic. To say the least, it's good for the soul */
		struct timespec deadline, now;
		clock_gettime(CLOCK_MONOTONIC, &deadline);
		deadline.tv_nsec += 500 * 1000 * 1000;
		if (deadline.tv_nsec >= 1000000000) {
			deadline.tv_nsec -= 1000000000;
			deadline.tv_sec++;
		}

		int status;
		int done = 0;
		while (!done) {
			pid_t r = waitpid(cpid, &status, WNOHANG);
			if (r == cpid) {
				done = 1;
				if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
					fprintf(stderr, "vindle autostart: '%s' exited with status %d\n",
					        cmd, WEXITSTATUS(status));
			} else {
				clock_gettime(CLOCK_MONOTONIC, &now);
				if (now.tv_sec > deadline.tv_sec ||
				    (now.tv_sec == deadline.tv_sec &&
				     now.tv_nsec >= deadline.tv_nsec))
					break; /* looks like a daemon, move on */
				struct timespec sl = { .tv_sec = 0, .tv_nsec = 50 * 1000 * 1000 };
				nanosleep(&sl, NULL);
			}
		}
	}

	_exit(0);
}

/* inotify watcher */

/* The watch sits on the parent directory, filtered by basename,
 * so atomic rename-over saves and delete-recreate both reload. */
static int
watch_drain(WatchState *ws)
{
	_Alignas(struct inotify_event) char buf[4096];
	ssize_t len = read(ws->inotify_fd, buf, sizeof(buf));
	int changed = 0;

	if (len <= 0) {
		if (len < 0 && errno != EAGAIN)
			perror("vindle config: inotify read");
		return 0;
	}

	for (char *p = buf; p < buf + len; ) {
		struct inotify_event *e = (struct inotify_event *)p;
		int hit = e->len && (e->mask & (IN_CLOSE_WRITE | IN_MOVED_TO)) &&
		          ((e->wd == ws->watch_fd && !strcmp(e->name, ws->base)) ||
		           (ws->watch_fd2 >= 0 && e->wd == ws->watch_fd2 &&
		            !strcmp(e->name, ws->base2)));

		if ((e->mask & IN_Q_OVERFLOW) || hit)
			changed = 1;
		p += sizeof(*e) + e->len;
	}
	return changed;
}

static void
watch_load(WatchState *ws)
{
	Config *fresh = calloc(1, sizeof(Config));

	if (!fresh)
		return;
	if (config_load(ws->path, fresh) == 0) {
		fprintf(stderr, "vindle config: reloaded '%s'\n", ws->path);
		if (ws->cb)
			ws->cb(fresh, ws->userdata);
	} else {
		fprintf(stderr, "vindle config: reload failed, keeping old config. "
		        "Story of my life.\n");
	}
	free(fresh);
}

/* Coalesce save storms: reload once shortly after the last write,
 * so a slow parse is not repeated for every intermediate file. */
static int
watch_timer(void *data)
{
	WatchState *ws = data;

	watch_drain(ws);
	watch_load(ws);
	return 0;
}

static int
watch_dispatch(int fd, uint32_t mask, void *data)
{
	WatchState *ws = data;

	(void)fd;
	(void)mask;
	if (!watch_drain(ws))
		return 0;
	if (ws->timer_src &&
	    wl_event_source_timer_update(ws->timer_src, 50) == 0)
		return 0;
	watch_load(ws);
	return 0;
}

struct wl_event_source *
config_watch_start(struct wl_event_loop *loop, const char *path,
                   config_reload_cb cb, void *userdata)
{
	WatchState *ws = calloc(1, sizeof(*ws));
	if (!ws) return NULL;

	if (strlen(path) >= sizeof(ws->path)) {
		fprintf(stderr, "vindle config: path too long to watch '%s'\n", path);
		free(ws);
		return NULL;
	}

	ws->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (ws->inotify_fd < 0) {
		perror("vindle config: inotify_init1");
		free(ws);
		return NULL;
	}

	strncpy(ws->path, path, sizeof(ws->path) - 1);
	ws->path[sizeof(ws->path) - 1] = '\0';
	ws->watch_fd2 = -1;
	{
		const char *slash = strrchr(path, '/');
		char dir[1024];
		const char *base;

		if (slash && slash != path) {
			size_t dirlen = (size_t)(slash - path);

			memcpy(dir, path, dirlen);
			dir[dirlen] = '\0';
			base = slash + 1;
		} else if (slash) {
			snprintf(dir, sizeof(dir), "/");
			base = slash + 1;
		} else {
			snprintf(dir, sizeof(dir), ".");
			base = path;
		}
		strncpy(ws->base, base, sizeof(ws->base) - 1);
		ws->base[sizeof(ws->base) - 1] = '\0';
		ws->watch_fd = inotify_add_watch(ws->inotify_fd, dir,
		                                  IN_CLOSE_WRITE | IN_MOVED_TO);
		/* A symlinked config can be written in its target directory,
		 * which the link directory watch never sees. */
		{
			char resolved[1024];

			if (realpath(path, resolved)) {
				const char *slash2 = strrchr(resolved, '/');
				const char *base2 = slash2 ? slash2 + 1 : resolved;
				char dir2[1024];
				size_t dir2len;

				if (slash2 && slash2 != resolved) {
					dir2len = (size_t)(slash2 - resolved);
					memcpy(dir2, resolved, dir2len);
					dir2[dir2len] = '\0';
				} else if (slash2) {
					snprintf(dir2, sizeof(dir2), "/");
				} else {
					snprintf(dir2, sizeof(dir2), ".");
				}
				if (strcmp(dir2, dir) || strcmp(base2, base)) {
					strncpy(ws->base2, base2, sizeof(ws->base2) - 1);
					ws->base2[sizeof(ws->base2) - 1] = '\0';
					ws->watch_fd2 = inotify_add_watch(ws->inotify_fd, dir2,
					                                  IN_CLOSE_WRITE | IN_MOVED_TO);
					if (ws->watch_fd2 < 0)
						perror("vindle config: inotify_add_watch (resolved)");
				}
			}
		}
	}
	if (ws->watch_fd < 0) {
		perror("vindle config: inotify_add_watch");
		close(ws->inotify_fd);
		free(ws);
		return NULL;
	}
	ws->cb       = cb;
	ws->userdata = userdata;

	struct wl_event_source *src = wl_event_loop_add_fd(
		loop, ws->inotify_fd,
		WL_EVENT_READABLE,
		watch_dispatch, ws
	);

	if (!src) {
		fprintf(stderr, "vindle config: failed to add inotify to event loop. "
		        "Classic.\n");
		close(ws->inotify_fd);
		free(ws);
		return NULL;
	}

	ws->event_src = src;
	ws->timer_src = wl_event_loop_add_timer(loop, watch_timer, ws);
	if (!ws->timer_src)
		fprintf(stderr, "vindle config: debounce timer unavailable, reloading immediately\n");
	fprintf(stderr, "vindle config: watching '%s'\n", path);
	/* WatchState owns the real wl_event_source (ws->event_src);
	 * the cast keeps the public ABI as wl_event_source * without
	 * exposing WatchState. config_watch_stop casts back. */
	return (struct wl_event_source *)ws;
}

void
config_watch_stop(struct wl_event_source *src)
{
	if (!src) return;
	WatchState *ws = (WatchState *)src;
	if (ws->timer_src)
		wl_event_source_remove(ws->timer_src);
	wl_event_source_remove(ws->event_src);
	close(ws->inotify_fd);
	free(ws);
}
