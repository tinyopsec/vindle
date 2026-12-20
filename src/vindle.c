/*
 * See LICENSE file and licenses/ directory for copyright and license details.
 */
#include <errno.h>
#include <getopt.h>
#include <libinput.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_alpha_modifier_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_drm.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_group.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <xkbcommon/xkbcommon.h>
#ifdef XWAYLAND
#include <wlr/xwayland.h>
#include <xcb/xcb.h>
#include <xcb/xcb_icccm.h>
#endif

#include "util.h"
#include "parser/parser.h"

#ifndef VINDLE_ETCDIR
#define VINDLE_ETCDIR "/etc/vindle"
#endif

/* macros */
#define MAX(A, B)               ((A) > (B) ? (A) : (B))
#define MIN(A, B)               ((A) < (B) ? (A) : (B))
#define CLEANMASK(mask)         (mask & ~WLR_MODIFIER_CAPS)
#define VISIBLEON(C, M)         ((M) && (C)->mon == (M) && ((C)->tags & (M)->tagset[(M)->seltags]))
#define LENGTH(X)               (sizeof X / sizeof X[0])
#define END(A)                  ((A) + LENGTH(A))
#define TAGMASK                 ((1u << TAGCOUNT) - 1)
#define LISTEN(E, L, H)         wl_signal_add((E), ((L)->notify = (H), (L)))
#define LISTEN_STATIC(E, H)     do { struct wl_listener *_l = ecalloc(1, sizeof(*_l)); _l->notify = (H); wl_signal_add((E), _l); } while (0)

/* enums */
enum { CurNormal, CurPressed, CurMove, CurResize }; /* cursor */
enum { XDGShell, LayerShell, X11 }; /* client types */
enum { LyrBg, LyrBottom, LyrTile, LyrFloat, LyrTop, LyrFS, LyrOverlay, LyrBlock, NUM_LAYERS }; /* scene layers */

typedef union {
	int i;
	uint32_t ui;
	float f;
	const void *v;
} Arg;

typedef struct {
	unsigned int mod;
	unsigned int button;
	void (*func)(const Arg *);
	const Arg arg;
} Button;

typedef struct Monitor Monitor;
typedef struct {
	/* Must keep this field first */
	unsigned int type; /* XDGShell or X11* */

	Monitor *mon;
	struct wlr_scene_tree *scene;
	struct wlr_scene_rect *inner_border[4]; /* inner top, bottom, left, right */
	struct wlr_scene_rect *outer_border[4]; /* outer top, bottom, left, right */
	struct wlr_scene_tree *scene_surface;
	struct wl_list link;
	struct wl_list flink;
	struct wlr_box geom; /* layout-relative, includes border */
	struct wlr_box prev; /* layout-relative, includes border */
	struct wlr_box bounds; /* only width and height are used */
	union {
		struct wlr_xdg_surface *xdg;
		struct wlr_xwayland_surface *xwayland;
	} surface;
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wl_listener commit;
	struct wl_listener map;
	struct wl_listener maximize;
	struct wl_listener unmap;
	struct wl_listener destroy;
	struct wl_listener set_title;
	struct wl_listener fullscreen;
	struct wl_listener set_decoration_mode;
	struct wl_listener destroy_decoration;
#ifdef XWAYLAND
	struct wl_listener activate;
	struct wl_listener associate;
	struct wl_listener dissociate;
	struct wl_listener configure;
	struct wl_listener set_hints;
#endif
	unsigned int bw;  /* total border width = ibw + obw */
	unsigned int ibw; /* inner border width */
	unsigned int obw; /* outer border width */
	uint32_t tags;
	int isfloating, isurgent, isfullscreen;
	int suspended; /* last visibility sent to the client, avoids repeat configures */
	uint32_t resize; /* configure serial of a pending resize */

	/* geometry animation state. c->geom stays the protocol truth and
	 * the tween target; the scene tree is drawn at the interpolated
	 * box until the tween finishes. */
	struct wlr_box anim_last;  /* box the tree is drawn at right now */
	struct wlr_box anim_from, anim_to;
	uint32_t anim_t0, anim_dur;
	int anim_running;
	int anim_fade;      /* fade opacity 0 -> 1 while running */
	int anim_pending_open; /* first resize of a fresh window animates */
	int anim_tagin;     /* slide in from a monitor edge, value is the direction */
	int anim_retarget;  /* started mid-flight: ease from the curve's steep
	                     * midpoint instead of its slow start, see anim_ease_retarget() */
	float anim_opacity;   /* scene opacity now, 1 when idle */
	float anim_fade_from; /* opacity at tween start, for retarget continuity */
	float inner_col[4], outer_col[4]; /* base border colors for alpha fades */
} Client;

typedef struct {
	uint32_t mod;
	xkb_keysym_t keysym;
	void (*func)(const Arg *);
	const Arg arg;
} Key;

typedef struct {
	struct wlr_keyboard_group *wlr_group;

	int nsyms;
	const xkb_keysym_t *keysyms; /* invalid if nsyms == 0 */
	uint32_t mods; /* invalid if nsyms == 0 */
	struct wl_event_source *key_repeat_source;

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
} KeyboardGroup;

typedef struct {
	/* Must keep this field first */
	unsigned int type; /* LayerShell */

	Monitor *mon;
	struct wlr_scene_tree *scene;
	struct wlr_scene_tree *popups;
	struct wlr_scene_layer_surface_v1 *scene_layer;
	struct wl_list link;
	int mapped;
	struct wlr_layer_surface_v1 *layer_surface;

	struct wl_listener destroy;
	struct wl_listener unmap;
	struct wl_listener surface_commit;
} LayerSurface;

typedef struct {
	const char *symbol;
	void (*arrange)(Monitor *);
} Layout;

#ifndef TAGCOUNT
#define TAGCOUNT 9
#endif

/* dwindle tree */
typedef struct DwindleNode DwindleNode;
struct DwindleNode {
	DwindleNode   *children[2]; 
	DwindleNode   *parent;
	Client        *client;     
	struct wlr_box box;
	int            split_top; 
	int            is_node;  
};

/* which physical edge of its old box a leaf's geometry moved toward/from */
typedef enum { EDGE_NONE, EDGE_LEFT, EDGE_RIGHT, EDGE_TOP, EDGE_BOTTOM } DwindleEdge;

/* Filled in by dwindle_insert()/dwindle_remove() when a non-NULL hint
 * pointer is passed in*/ 

/*Left untouched (caller should zero it first) if
 * the operation didn't actually split/collapse anything, i.e. first
 * insert into an empty tree. */

typedef struct {
	DwindleEdge edge;        
	struct wlr_box old_box;  
} DwindleHint;

struct Monitor {
	struct wl_list link;
	struct wlr_output *wlr_output;
	struct wlr_scene_output *scene_output;
	struct wlr_scene_rect *fullscreen_bg; /* See createmon() for info */
	struct wl_listener frame;
	struct wl_listener destroy;
	struct wl_listener request_state;
	struct wl_listener destroy_lock_surface;
	struct wlr_session_lock_surface_v1 *lock_surface;
	struct wlr_box m; /* monitor area, layout-relative */
	struct wlr_box w; /* window area, layout-relative */
	struct wl_list layers[4]; /* LayerSurface.link */
	const Layout *lt[2];
	int gaps;
	unsigned int seltags;
	struct wlr_ext_workspace_group_handle_v1 *ext_group;
	unsigned int sellt;
	uint32_t tagset[2];
	float mfact;
	int gamma_lut_changed;
	int nmaster;
	char ltsymbol[16];
	int asleep;
	DwindleNode *dwindle_root[TAGCOUNT]; /* one tree per tag */
	Client      *dwindle_focus[TAGCOUNT]; /* insertion anchor, one per tag */
};

typedef struct {
	const char *name;
	float mfact;
	int nmaster;
	float scale;
	const Layout *lt;
	enum wl_output_transform rr;
	int x, y;
} MonitorRule;

typedef struct {
	struct wlr_pointer_constraint_v1 *constraint;
	struct wl_listener destroy;
} PointerConstraint;

typedef struct {
	const char *id;
	const char *title;
	uint32_t tags;
	int isfloating;
	int monitor;
} Rule;

typedef struct {
	struct wlr_scene_tree *scene;

	struct wlr_session_lock_v1 *lock;
	struct wl_listener new_surface;
	struct wl_listener unlock;
	struct wl_listener destroy;
} SessionLock;

/* function declarations */
static void applybounds(Client *c, struct wlr_box *bbox);
static void applyrules(Client *c);
static void anim_curve_init(void);
static float anim_ease(float x);
static float anim_ease_retarget(float x);
static void anim_finish(Client *c);
static void anim_fadeout_close(Client *c);
static void anim_fadeout_tag(Client *c, int dir);
static int anim_step(Client *c, uint32_t now);
static void anim_tag_switch(Monitor *m, uint32_t oldtags, uint32_t newtags);
static void anim_tag_finish_pending(Monitor *m);
static void anim_target(Client *c);
static void anim_kick(Monitor *m);
static int fadeouts_step(Monitor *m, uint32_t now);
static void fadeouts_destroy_mon(Monitor *m);
static void fadeouts_destroy_all(void);
static void client_draw_box(Client *c, const struct wlr_box *b);
static uint32_t now_ms(void);
static void arrange(Monitor *m);
static void arrangelayer(Monitor *m, struct wl_list *list,
		struct wlr_box *usable_area, int exclusive);
static void arrangelayers(Monitor *m);
static void axisnotify(struct wl_listener *listener, void *data);
static void buttonpress(struct wl_listener *listener, void *data);
static void chvt(const Arg *arg);
static void checkidleinhibitor(struct wlr_surface *exclude);
static void cleanup(void);
static void cleanupmon(struct wl_listener *listener, void *data);
static void cleanuplisteners(void);
static void closemon(Monitor *m);
static void dwindle_free_tree(DwindleNode *n);
static void dwindle_remove_client(Client *c);
static void dwindle_insert(DwindleNode **root, Client *new_c, Client *focused, DwindleHint *hint);
static void dwindle_remove(DwindleNode **root, Client *c, DwindleHint *hint);
static inline int current_tag_idx(Monitor *m);
static void commitlayersurfacenotify(struct wl_listener *listener, void *data);
static void commitnotify(struct wl_listener *listener, void *data);
static void commitpopup(struct wl_listener *listener, void *data);
static void createdecoration(struct wl_listener *listener, void *data);
static void createidleinhibitor(struct wl_listener *listener, void *data);
static void createkeyboard(struct wlr_keyboard *keyboard);
static KeyboardGroup *createkeyboardgroup(void);
static void createlayersurface(struct wl_listener *listener, void *data);
static void createlocksurface(struct wl_listener *listener, void *data);
static void createmon(struct wl_listener *listener, void *data);
static void createnotify(struct wl_listener *listener, void *data);
static void createpointer(struct wlr_pointer *pointer);
static void createpointerconstraint(struct wl_listener *listener, void *data);
static void createpopup(struct wl_listener *listener, void *data);
static void cursorconstrain(struct wlr_pointer_constraint_v1 *constraint);
static void cursorframe(struct wl_listener *listener, void *data);
static void cursorwarptohint(void);
static void destroydecoration(struct wl_listener *listener, void *data);
static void destroydragicon(struct wl_listener *listener, void *data);
static void destroyidleinhibitor(struct wl_listener *listener, void *data);
static void destroylayersurfacenotify(struct wl_listener *listener, void *data);
static void destroylock(SessionLock *lock, int unlocked);
static void destroylocksurface(struct wl_listener *listener, void *data);
static void destroynotify(struct wl_listener *listener, void *data);
static void destroypointerconstraint(struct wl_listener *listener, void *data);
static void destroysessionlock(struct wl_listener *listener, void *data);
static void destroykeyboardgroup(struct wl_listener *listener, void *data);
static Monitor *dirtomon(enum wlr_direction dir);
static void focusclient(Client *c, int lift);
static void focusmon(const Arg *arg);
static void focusdir(const Arg *arg);
static void swapdir(const Arg *arg);
static Client *focustop(Monitor *m);
static void fullscreennotify(struct wl_listener *listener, void *data);
static void gpureset(struct wl_listener *listener, void *data);
static void handlesig(int signo);
static void inputdevice(struct wl_listener *listener, void *data);
static int keybinding(uint32_t mods, xkb_keysym_t sym);
static void keypress(struct wl_listener *listener, void *data);
static void keypressmod(struct wl_listener *listener, void *data);
static int keyrepeat(void *data);
static void killclient(const Arg *arg);
static void locksession(struct wl_listener *listener, void *data);
static void mapnotify(struct wl_listener *listener, void *data);
static void maximizenotify(struct wl_listener *listener, void *data);
static void motionabsolute(struct wl_listener *listener, void *data);
static void motionnotify(uint32_t time, struct wlr_input_device *device, double sx,
		double sy, double sx_unaccel, double sy_unaccel);
static void motionrelative(struct wl_listener *listener, void *data);
static void moveresize(const Arg *arg);
static void outputmgrapply(struct wl_listener *listener, void *data);
static void outputmgrapplyortest(struct wlr_output_configuration_v1 *config, int test);
static void outputmgrtest(struct wl_listener *listener, void *data);
static void pointerfocus(Client *c, struct wlr_surface *surface,
		double sx, double sy, uint32_t time);
static void printstatus(void);
static void powermgrsetmode(struct wl_listener *listener, void *data);
static void quit(const Arg *arg);
static void rendermon(struct wl_listener *listener, void *data);
static void requestdecorationmode(struct wl_listener *listener, void *data);
static void requeststartdrag(struct wl_listener *listener, void *data);
static void requestmonstate(struct wl_listener *listener, void *data);
static void resize(Client *c, struct wlr_box geo, int interact);
static void run(char *startup_cmd);
static void setcursor(struct wl_listener *listener, void *data);
static void setcursorshape(struct wl_listener *listener, void *data);
static void setfloating(Client *c, int floating);
static void setfullscreen(Client *c, int fullscreen);
static void setlayout(const Arg *arg);
static void setmon(Client *c, Monitor *m, uint32_t newtags);
static void setpsel(struct wl_listener *listener, void *data);
static void setsel(struct wl_listener *listener, void *data);
static void setup(void);
static void spawn(const Arg *arg);
static void startdrag(struct wl_listener *listener, void *data);
static void tag(const Arg *arg);
static void tagmon(const Arg *arg);
static void dwindle(Monitor *m);
static void togglefloating(const Arg *arg);
static void togglefullscreen(const Arg *arg);
static void togglegaps(const Arg *arg);
static void toggletag(const Arg *arg);
static void toggleview(const Arg *arg);
static void unlocksession(struct wl_listener *listener, void *data);
static void unmaplayersurfacenotify(struct wl_listener *listener, void *data);
static void unmapnotify(struct wl_listener *listener, void *data);
static void updatemons(struct wl_listener *listener, void *data);
static void updatetitle(struct wl_listener *listener, void *data);
static void urgent(struct wl_listener *listener, void *data);
static void view(const Arg *arg);
static void virtualkeyboard(struct wl_listener *listener, void *data);
static void virtualpointer(struct wl_listener *listener, void *data);
static Monitor *xytomon(double x, double y);
static void xytonode(double x, double y, struct wlr_surface **psurface,
		Client **pc, LayerSurface **pl, double *nx, double *ny);

/* variables */
static pid_t child_pid = -1;
static int locked;
static void *exclusive_focus;
static struct wl_display *dpy;
static struct wl_event_loop *event_loop;
static struct wlr_backend *backend;
static struct wlr_scene *scene;
static struct wlr_scene_tree *layers[NUM_LAYERS];
static struct wlr_scene_tree *drag_icon;
/* Map from ZWLR_LAYER_SHELL_* constants to Lyr* enum */
static const int layermap[] = { LyrBg, LyrBottom, LyrTop, LyrOverlay };
static struct wlr_renderer *drw;
static struct wlr_allocator *alloc;
static struct wlr_compositor *compositor;
static struct wlr_session *session;

static struct wlr_xdg_shell *xdg_shell;
static struct wlr_xdg_activation_v1 *activation;
static struct wlr_xdg_decoration_manager_v1 *xdg_decoration_mgr;
static struct wl_list clients; /* tiling order */
static struct wl_list fstack;  /* focus order */
static struct wlr_idle_notifier_v1 *idle_notifier;
static struct wlr_idle_inhibit_manager_v1 *idle_inhibit_mgr;
static struct wlr_layer_shell_v1 *layer_shell;
static struct wlr_output_manager_v1 *output_mgr;
static struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard_mgr;
static struct wlr_virtual_pointer_manager_v1 *virtual_pointer_mgr;
static struct wlr_cursor_shape_manager_v1 *cursor_shape_mgr;
static struct wlr_output_power_manager_v1 *power_mgr;

static struct wlr_pointer_constraints_v1 *pointer_constraints;
static struct wlr_relative_pointer_manager_v1 *relative_pointer_mgr;
static struct wlr_pointer_constraint_v1 *active_constraint;

static struct wlr_cursor *cursor;
static struct wlr_xcursor_manager *cursor_mgr;

static struct wlr_scene_rect *root_bg;
static struct wlr_session_lock_manager_v1 *session_lock_mgr;
static struct wlr_scene_rect *locked_bg;
static struct wlr_session_lock_v1 *cur_lock;

static struct wlr_seat *seat;
static KeyboardGroup *kb_group;
static unsigned int cursor_mode;
static Client *grabc;
static int grabcx, grabcy; /* client-relative */

/* Tile-drag keeps the window's tile size for the whole gesture and only
 * detaches it to the float layer: grab where held, drop where released. */

static struct wlr_output_layout *output_layout;
static struct wlr_box sgeom;
static struct wl_list mons;
static Monitor *selmon;

/* global event handlers */
static struct wl_listener cursor_axis = {.notify = axisnotify};
static struct wl_listener cursor_button = {.notify = buttonpress};
static struct wl_listener cursor_frame = {.notify = cursorframe};
static struct wl_listener cursor_motion = {.notify = motionrelative};
static struct wl_listener cursor_motion_absolute = {.notify = motionabsolute};
static struct wl_listener gpu_reset = {.notify = gpureset};
static struct wl_listener layout_change = {.notify = updatemons};
static struct wl_listener new_idle_inhibitor = {.notify = createidleinhibitor};
static struct wl_listener new_input_device = {.notify = inputdevice};
static struct wl_listener new_virtual_keyboard = {.notify = virtualkeyboard};
static struct wl_listener new_virtual_pointer = {.notify = virtualpointer};
static struct wl_listener new_pointer_constraint = {.notify = createpointerconstraint};
static struct wl_listener new_output = {.notify = createmon};
static struct wl_listener new_xdg_toplevel = {.notify = createnotify};
static struct wl_listener new_xdg_popup = {.notify = createpopup};
static struct wl_listener new_xdg_decoration = {.notify = createdecoration};
static struct wl_listener new_layer_surface = {.notify = createlayersurface};
static struct wl_listener output_mgr_apply = {.notify = outputmgrapply};
static struct wl_listener output_mgr_test = {.notify = outputmgrtest};
static struct wl_listener output_power_mgr_set_mode = {.notify = powermgrsetmode};
static struct wl_listener request_activate = {.notify = urgent};
static struct wl_listener request_cursor = {.notify = setcursor};
static struct wl_listener request_set_psel = {.notify = setpsel};
static struct wl_listener request_set_sel = {.notify = setsel};
static struct wl_listener request_set_cursor_shape = {.notify = setcursorshape};
static struct wl_listener request_start_drag = {.notify = requeststartdrag};
static struct wl_listener start_drag = {.notify = startdrag};
static struct wl_listener new_session_lock = {.notify = locksession};

#ifdef XWAYLAND
static void activatex11(struct wl_listener *listener, void *data);
static void associatex11(struct wl_listener *listener, void *data);
static void configurex11(struct wl_listener *listener, void *data);
static void createnotifyx11(struct wl_listener *listener, void *data);
static void dissociatex11(struct wl_listener *listener, void *data);
static void sethints(struct wl_listener *listener, void *data);
static void xwaylandready(struct wl_listener *listener, void *data);
static struct wl_listener new_xwayland_surface = {.notify = createnotifyx11};
static struct wl_listener xwayland_ready = {.notify = xwaylandready};
static struct wlr_xwayland *xwayland;
#endif

/* Runtime config */

static Config cfg;
static struct wl_event_source *cfg_watch_src;
static const char *custom_cfg_path;

/* Close and tag-out animations run on snapshot trees that outlive
 * their client. Buffers are shared by reference, nothing is copied. */
typedef struct FadePart {
	struct wlr_scene_node *node; /* rect or buffer inside the snapshot */
	int x, y, w, h;              /* base geometry, scaled on zoom */
	float col[4];                /* rect base color */
} FadePart;

typedef struct Fadeout {
	struct wl_list link;
	struct wlr_scene_tree *tree;
	Monitor *mon;
	struct wlr_box from, to;
	uint32_t t0, dur;
	int fade;  /* fade opacity to 0 */
	int zoom;  /* scale parts instead of only moving */
	float fade_from; /* buffer opacity at snapshot, 1 normally */
	FadePart parts[128];
	int nparts;
	int ncopy; /* copied nodes total, guards the empty snapshot check */
} Fadeout;

static struct wl_list fadeouts;

#include "config.h"

/* attempt to encapsulate suck into one file */
#include "client.h"
#include "dwl-ipc.h"
#include "ext-workspace.h"

/* function implementations */
void
applybounds(Client *c, struct wlr_box *bbox)
{
	/* set minimum possible */
	c->geom.width = MAX(1 + 2 * (int)c->bw, c->geom.width);
	c->geom.height = MAX(1 + 2 * (int)c->bw, c->geom.height);

	if (c->geom.x >= bbox->x + bbox->width)
		c->geom.x = bbox->x + bbox->width - c->geom.width;
	if (c->geom.y >= bbox->y + bbox->height)
		c->geom.y = bbox->y + bbox->height - c->geom.height;
	if (c->geom.x + c->geom.width <= bbox->x)
		c->geom.x = bbox->x;
	if (c->geom.y + c->geom.height <= bbox->y)
		c->geom.y = bbox->y;
}

void
applyrules(Client *c)
{
	/* rule matching */
	const char *appid, *title;
	uint32_t newtags = 0;
	int i, ri;
	Monitor *mon = selmon, *m;

	appid = client_get_appid(c);
	title = client_get_title(c);

	for (ri = 0; ri < cfg.nrules; ri++) {
		const CfgRule *r = &cfg.rules[ri];
		if ((!r->title[0] || strstr(title, r->title))
				&& (!r->app_id[0] || strstr(appid, r->app_id))) {
			c->isfloating = r->floating;
			newtags |= r->tags & TAGMASK;
			i = 0;
			wl_list_for_each(m, &mons, link) {
				if (r->monitor == i++)
					mon = m;
			}
		}
	}

	c->isfloating |= client_is_float_type(c);
	setmon(c, mon, newtags);
}

/* The backdrop sits above the tile layer: enabling it during a tag
 * switch hides the leaving snapshot as it slides out. */
static int
mon_animating(Monitor *m)
{
	Client *c;
	Fadeout *f;

	if (!cfg.animations.enabled)
		return 0;
	wl_list_for_each(f, &fadeouts, link)
		if (f->mon == m)
			return 1;
	wl_list_for_each(c, &clients, link)
		if (c->mon == m && (c->anim_running ||
				(c->anim_tagin && cfg.animations.duration_tag > 0)))
			return 1;
	return 0;
}

void
arrange(Monitor *m)
{
	Client *c;

	if (!m->wlr_output->enabled)
		return;

	wlr_scene_node_set_enabled(&m->fullscreen_bg->node,
			(c = focustop(m)) && c->isfullscreen && !mon_animating(m));

	strncpy(m->ltsymbol, m->lt[m->sellt]->symbol, LENGTH(m->ltsymbol) - 1);
	m->ltsymbol[LENGTH(m->ltsymbol) - 1] = '\0';

	/* We move all clients (except fullscreen and unmanaged) to LyrTile while
	 * in floating layout to avoid "real" floating clients be always on top */
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m || c->scene->node.parent == layers[LyrFS])
			continue;

		wlr_scene_node_reparent(&c->scene->node,
				(!m->lt[m->sellt]->arrange && c->isfloating)
						? layers[LyrTile]
						: (m->lt[m->sellt]->arrange && c->isfloating)
								? layers[LyrFloat]
								: c->scene->node.parent);
	}

	/* Run tiling (and any pending tag slide-in resizes) before flipping
	 * visibility, so arriving windows start their tween from the offscreen
	 * box instead of flashing at their final position for one frame. */
	if (m->lt[m->sellt]->arrange)
		m->lt[m->sellt]->arrange(m);
	anim_tag_finish_pending(m);

	wl_list_for_each(c, &clients, link) {
		if (c->mon == m) {
			wlr_scene_node_set_enabled(&c->scene->node, VISIBLEON(c, m));
			client_set_suspended(c, !VISIBLEON(c, m));
		}
	}

	motionnotify(0, NULL, 0, 0, 0, 0);
	checkidleinhibitor(NULL);
}

void
arrangelayer(Monitor *m, struct wl_list *list, struct wlr_box *usable_area, int exclusive)
{
	LayerSurface *l;
	struct wlr_box full_area = m->m;

	wl_list_for_each(l, list, link) {
		struct wlr_layer_surface_v1 *layer_surface = l->layer_surface;

		if (!layer_surface->initialized)
			continue;

		if (exclusive != (layer_surface->current.exclusive_zone > 0))
			continue;

		wlr_scene_layer_surface_v1_configure(l->scene_layer, &full_area, usable_area);
		wlr_scene_node_set_position(&l->popups->node, l->scene->node.x, l->scene->node.y);
	}
}

void
arrangelayers(Monitor *m)
{
	int i;
	struct wlr_box usable_area = m->m;
	LayerSurface *l;
	uint32_t layers_above_shell[] = {
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP,
	};
	if (!m->wlr_output->enabled)
		return;

	/* Arrange exclusive surfaces from top->bottom */
	for (i = 3; i >= 0; i--)
		arrangelayer(m, &m->layers[i], &usable_area, 1);

	if (!wlr_box_equal(&usable_area, &m->w)) {
		m->w = usable_area;
		arrange(m);
	}

	/* Arrange non-exclusive surfaces from top->bottom */
	for (i = 3; i >= 0; i--)
		arrangelayer(m, &m->layers[i], &usable_area, 0);

	/* Find topmost keyboard interactive layer, if such a layer exists */
	for (i = 0; i < (int)LENGTH(layers_above_shell); i++) {
		wl_list_for_each_reverse(l, &m->layers[layers_above_shell[i]], link) {
			if (locked || !l->layer_surface->current.keyboard_interactive || !l->mapped)
				continue;
			/* Deactivate the focused client. */
			focusclient(NULL, 0);
			exclusive_focus = l;
			client_notify_enter(l->layer_surface->surface, wlr_seat_get_keyboard(seat));
			return;
		}
	}
	/* A layer that lost keyboard interactivity while staying mapped
	 * must not keep exclusive focus pinned forever. */
	for (i = 0; i < (int)LENGTH(m->layers); i++) {
		wl_list_for_each(l, &m->layers[i], link) {
			if ((LayerSurface *)exclusive_focus == l) {
				exclusive_focus = NULL;
				focusclient(focustop(m), 1);
				return;
			}
		}
	}
}

void
axisnotify(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits an axis event,
	 * for example when you move the scroll wheel. */
	struct wlr_pointer_axis_event *event = data;
	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);
	wlr_seat_pointer_notify_axis(seat,
			event->time_msec, event->orientation, event->delta,
			event->delta_discrete, event->source, event->relative_direction);
}

static void dispatch_action(const char *action, const char (*args)[CFG_MAX_STRLEN], int nargs);

void
buttonpress(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_button_event *event = data;
	struct wlr_keyboard *keyboard;
	uint32_t mods;
	Client *c;

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	switch (event->state) {
	case WL_POINTER_BUTTON_STATE_PRESSED:
		if (cursor_mode == CurNormal)
			cursor_mode = CurPressed;
		{
			Monitor *at = xytomon(cursor->x, cursor->y);

			if (at)
				selmon = at;
		}
		if (locked)
			break;

		/* Change focus if the button was _pressed_ over a client */
		xytonode(cursor->x, cursor->y, NULL, &c, NULL, NULL, NULL);
		if (c && (!client_is_unmanaged(c) || client_wants_focus(c)))
			focusclient(c, 1);

		keyboard = wlr_seat_get_keyboard(seat);
		mods = keyboard ? wlr_keyboard_get_modifiers(keyboard) : 0;
		for (int i = 0; i < cfg.nbuttons; i++) {
			const CfgButton *b = &cfg.buttons[i];
			if (CLEANMASK(mods) == CLEANMASK(b->mods) &&
					event->button == b->button) {
				dispatch_action(b->action, b->args, b->nargs);
				return;
			}
		}
		break;
	case WL_POINTER_BUTTON_STATE_RELEASED:
		/* If you released any buttons, we exit interactive move/resize mode. */
		if (!locked && grabc && cursor_mode != CurNormal && cursor_mode != CurPressed) {
			wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");
			cursor_mode = CurNormal;
			/* Drop the window off on its new monitor. xytomon may return
			 * NULL between outputs; keep the old monitor then instead of
			 * orphaning the client (c->mon = NULL hides it everywhere). */
			selmon = xytomon(cursor->x, cursor->y);
			if (!selmon)
				selmon = grabc->mon;
			setmon(grabc, selmon, 0);
			grabc = NULL;
			return;
		}
		cursor_mode = CurNormal;
		break;
	}
	/* If the event wasn't handled by the compositor, notify the client with
	 * pointer focus that a button press has occurred */
	wlr_seat_pointer_notify_button(seat,
			event->time_msec, event->button, event->state);
}

void
chvt(const Arg *arg)
{
	if (!session) {
		fprintf(stderr, "vindle: chvt: no session (not running on DRM)\n");
		return;
	}
	wlr_session_change_vt(session, arg->ui);
}

void
checkidleinhibitor(struct wlr_surface *exclude)
{
	int inhibited = 0, unused_lx, unused_ly;
	struct wlr_idle_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &idle_inhibit_mgr->inhibitors, link) {
		struct wlr_surface *surface = wlr_surface_get_root_surface(inhibitor->surface);
		struct wlr_scene_tree *tree = surface->data;
		if (exclude != surface && (cfg.bypass_surface_visibility || (!tree
				|| wlr_scene_node_coords(&tree->node, &unused_lx, &unused_ly)))) {
			inhibited = 1;
			break;
		}
	}

	wlr_idle_notifier_v1_set_inhibited(idle_notifier, inhibited);
}

void
cleanup(void)
{
	config_watch_stop(cfg_watch_src);
	cfg_watch_src = NULL;
	cleanuplisteners();
	/* fadeout snapshots own scene trees, free them before the scene */
	fadeouts_destroy_all();
#ifdef XWAYLAND
	if (xwayland) {
		wlr_xwayland_destroy(xwayland);
		xwayland = NULL;
	}
#endif
	wl_display_destroy_clients(dpy);
	if (child_pid > 0) {
		kill(-child_pid, SIGTERM);
		waitpid(child_pid, NULL, 0);
	}
	if (cursor_mgr)
		wlr_xcursor_manager_destroy(cursor_mgr);

	if (kb_group)
		destroykeyboardgroup(&kb_group->destroy, NULL);

	/* If it's not destroyed manually, it will cause a use-after-free of wlr_seat.
	 * Destroy it until it's fixed on the wlroots side */
	if (backend)
		wlr_backend_destroy(backend);

	if (dpy)
		wl_display_destroy(dpy);
	/* Destroy after the wayland display (when the monitors are already destroyed)
	   to avoid destroying them with an invalid scene output. */
	if (scene)
		wlr_scene_node_destroy(&scene->tree.node);
}

void
cleanupmon(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, destroy);
	LayerSurface *l, *tmp;
	size_t i;

	/* m->layers[i] are intentionally not unlinked */
	for (i = 0; i < LENGTH(m->layers); i++) {
		wl_list_for_each_safe(l, tmp, &m->layers[i], link)
			wlr_layer_surface_v1_destroy(l->layer_surface);
	}

	wl_list_remove(&m->destroy.link);
	wl_list_remove(&m->frame.link);
	wl_list_remove(&m->link);
	wl_list_remove(&m->request_state.link);
	if (m->lock_surface)
		destroylocksurface(&m->destroy_lock_surface, NULL);
	m->wlr_output->data = NULL;
	wlr_output_layout_remove(output_layout, m->wlr_output);
	wlr_scene_output_destroy(m->scene_output);

	closemon(m);
	ipc_cleanupmon(m);
	ext_workspace_cleanupmon(m);
	fadeouts_destroy_mon(m);
	for (int i = 0; i < TAGCOUNT; i++) {
		dwindle_free_tree(m->dwindle_root[i]);
		m->dwindle_root[i] = NULL;
	}
	wlr_scene_node_destroy(&m->fullscreen_bg->node);
	free(m);
}

void
cleanuplisteners(void)
{
	wl_list_remove(&cursor_axis.link);
	wl_list_remove(&cursor_button.link);
	wl_list_remove(&cursor_frame.link);
	wl_list_remove(&cursor_motion.link);
	wl_list_remove(&cursor_motion_absolute.link);
	wl_list_remove(&gpu_reset.link);
	wl_list_remove(&new_idle_inhibitor.link);
	wl_list_remove(&layout_change.link);
	wl_list_remove(&new_input_device.link);
	wl_list_remove(&new_virtual_keyboard.link);
	wl_list_remove(&new_virtual_pointer.link);
	wl_list_remove(&new_pointer_constraint.link);
	wl_list_remove(&new_output.link);
	wl_list_remove(&new_xdg_toplevel.link);
	wl_list_remove(&new_xdg_decoration.link);
	wl_list_remove(&new_xdg_popup.link);
	wl_list_remove(&new_layer_surface.link);
	wl_list_remove(&output_mgr_apply.link);
	wl_list_remove(&output_mgr_test.link);
	wl_list_remove(&output_power_mgr_set_mode.link);
	wl_list_remove(&request_activate.link);
	wl_list_remove(&request_cursor.link);
	wl_list_remove(&request_set_psel.link);
	wl_list_remove(&request_set_sel.link);
	wl_list_remove(&request_set_cursor_shape.link);
	wl_list_remove(&request_start_drag.link);
	wl_list_remove(&start_drag.link);
	wl_list_remove(&new_session_lock.link);
#ifdef XWAYLAND
	/* Added only when wlr_xwayland_create succeeds (see setup);
	 * removing never-added listeners corrupts the list (B1). */
	if (xwayland) {
		wl_list_remove(&new_xwayland_surface.link);
		wl_list_remove(&xwayland_ready.link);
	}
#endif
}

void
closemon(Monitor *m)
{
	/* update selmon if needed and
	 * move closed monitor's clients to the focused one */
	Client *c;
	int nmons = wl_list_length(&mons);
	if (!nmons) {
		selmon = NULL;
	} else if (m == selmon) {
		Monitor *cand;

		selmon = NULL;
		wl_list_for_each(cand, &mons, link) {
			if (cand->wlr_output->enabled) {
				selmon = cand;
				break;
			}
		}
	}

	wl_list_for_each(c, &clients, link) {
		if (c->mon == m && c->isfloating && c->geom.x > m->m.width)
			resize(c, (struct wlr_box){.x = c->geom.x - m->w.width, .y = c->geom.y,
					.width = c->geom.width, .height = c->geom.height}, 0);
		if (c->mon == m)
			setmon(c, selmon, c->tags);
	}
	/* A disabled output gets no frames, so its fadeouts never step. */
	fadeouts_destroy_mon(m);
	focusclient(focustop(selmon), 1);
	printstatus();
}

void
commitlayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, surface_commit);
	struct wlr_layer_surface_v1 *layer_surface = l->layer_surface;
	struct wlr_scene_tree *scene_layer = layers[layermap[layer_surface->current.layer]];
	struct wlr_layer_surface_v1_state old_state;

	if (l->layer_surface->initial_commit) {
		client_set_scale(layer_surface->surface, l->mon->wlr_output->scale);

		/* Temporarily set the layer's current state to pending
		 * so that we can easily arrange it */
		old_state = l->layer_surface->current;
		l->layer_surface->current = l->layer_surface->pending;
		arrangelayers(l->mon);
		l->layer_surface->current = old_state;
		return;
	}

	if (layer_surface->current.committed == 0 && l->mapped == layer_surface->surface->mapped)
		return;
	l->mapped = layer_surface->surface->mapped;

	if (scene_layer != l->scene->node.parent) {
		wlr_scene_node_reparent(&l->scene->node, scene_layer);
		wl_list_remove(&l->link);
		wl_list_insert(&l->mon->layers[layer_surface->current.layer], &l->link);
		wlr_scene_node_reparent(&l->popups->node, (layer_surface->current.layer
				< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer));
	}

	arrangelayers(l->mon);
}

void
commitnotify(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, commit);

	if (c->surface.xdg->initial_commit) {
		/*
		 * Get the monitor this client will be rendered on
		 * Note that if the user set a rule in which the client is placed on
		 * a different monitor based on its title, this will likely select
		 * a wrong monitor.
		 */
		applyrules(c);
		if (c->mon) {
			client_set_scale(client_surface(c), c->mon->wlr_output->scale);
		}
		setmon(c, NULL, 0); /* Make sure to reapply rules in mapnotify() */

		wlr_xdg_toplevel_set_wm_capabilities(c->surface.xdg->toplevel,
				WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
		if (c->decoration)
			requestdecorationmode(&c->set_decoration_mode, c->decoration);
		wlr_xdg_toplevel_set_size(c->surface.xdg->toplevel, 0, 0);
		return;
	}

	resize(c, c->geom, (c->isfloating && !c->isfullscreen));

	/* mark a pending resize as completed */
	if (c->resize && c->resize <= c->surface.xdg->current.configure_serial)
		c->resize = 0;
}

void
commitpopup(struct wl_listener *listener, void *data)
{
	struct wlr_surface *surface = data;
	struct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(surface);
	LayerSurface *l = NULL;
	Client *c = NULL;
	struct wlr_box box;
	int type = -1;

	if (!popup->base->initial_commit)
		return;

	type = toplevel_from_wlr_surface(popup->base->surface, &c, &l);
	if (!popup->parent || type < 0)
		return;
	popup->base->surface->data = wlr_scene_xdg_surface_create(
			popup->parent->data, popup->base);
	if ((l && !l->mon) || (c && !c->mon)) {
		wlr_xdg_popup_destroy(popup);
		return;
	}
	box = type == LayerShell ? l->mon->m : c->mon->w;
	box.x -= (type == LayerShell ? l->scene->node.x : c->geom.x);
	box.y -= (type == LayerShell ? l->scene->node.y : c->geom.y);
	wlr_xdg_popup_unconstrain_from_box(popup, &box);
	wl_list_remove(&listener->link);
	free(listener);
}

void
createdecoration(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_toplevel_decoration_v1 *deco = data;
	Client *c = deco->toplevel->base->data;
	c->decoration = deco;

	LISTEN(&deco->events.request_mode, &c->set_decoration_mode, requestdecorationmode);
	LISTEN(&deco->events.destroy, &c->destroy_decoration, destroydecoration);

	requestdecorationmode(&c->set_decoration_mode, deco);
}

void
createidleinhibitor(struct wl_listener *listener, void *data)
{
	struct wlr_idle_inhibitor_v1 *idle_inhibitor = data;
	LISTEN_STATIC(&idle_inhibitor->events.destroy, destroyidleinhibitor);

	checkidleinhibitor(NULL);
}

void
createkeyboard(struct wlr_keyboard *keyboard)
{
	/* Set the keymap to match the group keymap */
	wlr_keyboard_set_keymap(keyboard, kb_group->wlr_group->keyboard.keymap);

	/* Add the new keyboard to the group */
	wlr_keyboard_group_add_keyboard(kb_group->wlr_group, keyboard);
}

KeyboardGroup *
createkeyboardgroup(void)
{
	KeyboardGroup *group = ecalloc(1, sizeof(*group));
	struct xkb_context *context;
	struct xkb_keymap *keymap;

	group->wlr_group = wlr_keyboard_group_create();
	group->wlr_group->data = group;

	/* Prepare an XKB keymap and assign it to the keyboard group.
	 * layout/variant/options come from input.* in config.lua,
	 * e.g. layout = "us,ru", options = "grp:alt_shift_toggle".
	 * Empty string = XKB default (pass NULL). */
	context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names names = {
		.rules   = NULL,
		.model   = NULL,
		.layout  = cfg.input.layout[0]  ? cfg.input.layout  : NULL,
		.variant = cfg.input.variant[0] ? cfg.input.variant : NULL,
		.options = cfg.input.options[0] ? cfg.input.options : NULL,
	};
	if (!(keymap = xkb_keymap_new_from_names(context, &names,
				XKB_KEYMAP_COMPILE_NO_FLAGS)))
		die("failed to compile keymap");

	wlr_keyboard_set_keymap(&group->wlr_group->keyboard, keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);

	wlr_keyboard_set_repeat_info(&group->wlr_group->keyboard, cfg.input.repeat_rate, cfg.input.repeat_delay);

	/* Set up listeners for keyboard events */
	LISTEN(&group->wlr_group->keyboard.events.key, &group->key, keypress);
	LISTEN(&group->wlr_group->keyboard.events.modifiers, &group->modifiers, keypressmod);

	group->key_repeat_source = wl_event_loop_add_timer(event_loop, keyrepeat, group);

	/* A seat can only have one keyboard, but this is a limitation of the
	 * Wayland protocol - not wlroots. We assign all connected keyboards to the
	 * same wlr_keyboard_group, which provides a single wlr_keyboard interface for
	 * all of them. Set this combined wlr_keyboard as the seat keyboard.
	 */
	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	return group;
}

void
createlayersurface(struct wl_listener *listener, void *data)
{
	struct wlr_layer_surface_v1 *layer_surface = data;
	LayerSurface *l;
	struct wlr_surface *surface = layer_surface->surface;
	struct wlr_scene_tree *scene_layer = layers[layermap[layer_surface->pending.layer]];

	if (!layer_surface->output
			&& !(layer_surface->output = selmon ? selmon->wlr_output : NULL)) {
		wlr_layer_surface_v1_destroy(layer_surface);
		return;
	}

	l = layer_surface->data = ecalloc(1, sizeof(*l));
	l->type = LayerShell;
	LISTEN(&surface->events.commit, &l->surface_commit, commitlayersurfacenotify);
	LISTEN(&surface->events.unmap, &l->unmap, unmaplayersurfacenotify);
	LISTEN(&layer_surface->events.destroy, &l->destroy, destroylayersurfacenotify);

	l->layer_surface = layer_surface;
	l->mon = layer_surface->output->data;
	l->scene_layer = wlr_scene_layer_surface_v1_create(scene_layer, layer_surface);
	l->scene = l->scene_layer->tree;
	l->popups = surface->data = wlr_scene_tree_create(layer_surface->pending.layer
			< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer);
	l->scene->node.data = l->popups->node.data = l;

	wl_list_insert(&l->mon->layers[layer_surface->pending.layer],&l->link);
	wlr_surface_send_enter(surface, layer_surface->output);
}

void
createlocksurface(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, new_surface);
	struct wlr_session_lock_surface_v1 *lock_surface = data;
	Monitor *m = lock_surface->output->data;
	struct wlr_scene_tree *scene_tree = lock_surface->surface->data
			= wlr_scene_subsurface_tree_create(lock->scene, lock_surface->surface);
	m->lock_surface = lock_surface;

	wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
	wlr_session_lock_surface_v1_configure(lock_surface, m->m.width, m->m.height);

	LISTEN(&lock_surface->events.destroy, &m->destroy_lock_surface, destroylocksurface);

	if (m == selmon)
		client_notify_enter(lock_surface->surface, wlr_seat_get_keyboard(seat));
}

void
createmon(struct wl_listener *listener, void *data)
{
	/* This event is raised by the backend when a new output (aka a display or
	 * monitor) becomes available. */
	struct wlr_output *wlr_output = data;
	size_t i;
	struct wlr_output_state state;
	Monitor *m;

	if (!wlr_output_init_render(wlr_output, alloc, drw))
		return;

	m = wlr_output->data = ecalloc(1, sizeof(*m));
	m->wlr_output = wlr_output;

	for (i = 0; i < LENGTH(m->layers); i++)
		wl_list_init(&m->layers[i]);

	wlr_output_state_init(&state);
	/* Initialize monitor state using configured rules */
	m->tagset[0] = m->tagset[1] = 1;
	m->gaps = (cfg.appearance.gaps > 0) ? 1 : 0;
	{
		int ri;

		/* Defaults first: an output no rule matches must still
		 * get a layout instead of NULL layout pointers. */
		m->m.x = m->m.y = -1;
		m->mfact = 0.55f;
		m->nmaster = 1;
		m->lt[0] = &layouts[LENGTH(layouts) > 1 ? 1 : 0];
		m->lt[1] = &layouts[LENGTH(layouts) > 1 && m->lt[0] != &layouts[1]];
		strncpy(m->ltsymbol, m->lt[0]->symbol, LENGTH(m->ltsymbol) - 1);
		m->ltsymbol[LENGTH(m->ltsymbol) - 1] = '\0';
		wlr_output_state_set_scale(&state, 1.0);
		wlr_output_state_set_transform(&state, WL_OUTPUT_TRANSFORM_NORMAL);
		for (ri = 0; ri < cfg.nmonitors; ri++) {
			const CfgMonitorRule *r = &cfg.monitors[ri];
			if (!r->name[0] || strstr(wlr_output->name, r->name)) {
				m->m.x = r->x;
				m->m.y = r->y;
				m->mfact = r->mfact;
				m->nmaster = r->nmaster;
				/* Map layout name to layouts[] entry (it's not
				 * very useful I know) */
				m->lt[0] = &layouts[0]; /* default: floating */
				for (int li = 0; li < (int)LENGTH(layouts); li++) {
					if (layouts[li].symbol && !strcmp(r->layout, layouts[li].symbol)) {
						m->lt[0] = &layouts[li];
						break;
					}
					/* also match by arrange function name string */
					if (!strcmp(r->layout, "dwindle") && layouts[li].arrange == dwindle) {
						m->lt[0] = &layouts[li];
						break;
					}
				}
				m->lt[1] = &layouts[LENGTH(layouts) > 1 && m->lt[0] != &layouts[1]];
				strncpy(m->ltsymbol, m->lt[m->sellt]->symbol, LENGTH(m->ltsymbol) - 1);
				m->ltsymbol[LENGTH(m->ltsymbol) - 1] = '\0';
				wlr_output_state_set_scale(&state, r->scale);
				wlr_output_state_set_transform(&state, r->transform);
				break;
			}
		}
	}

	/* The mode is a tuple of (width, height, refresh rate), and each
	 * monitor supports only a specific set of modes. We just pick the
	 * monitor's preferred mode; a more sophisticated compositor would let
	 * the user configure it. */
	wlr_output_state_set_mode(&state, wlr_output_preferred_mode(wlr_output));

	/* Set up event listeners */
	LISTEN(&wlr_output->events.frame, &m->frame, rendermon);
	LISTEN(&wlr_output->events.destroy, &m->destroy, cleanupmon);
	LISTEN(&wlr_output->events.request_state, &m->request_state, requestmonstate);

	wlr_output_state_set_enabled(&state, 1);
	wlr_output_commit_state(wlr_output, &state);
	wlr_output_state_finish(&state);

	wl_list_insert(&mons, &m->link);
	ext_workspace_createmon(m);
	printstatus();

	/* The xdg-protocol specifies:
	 *
	 * If the fullscreened surface is not opaque, the compositor must make
	 * sure that other screen content not part of the same surface tree (made
	 * up of subsurfaces, popups or similarly coupled surfaces) are not
	 * visible below the fullscreened surface.
	 *
	 */

	/* updatemons() will resize and set correct position */
	m->fullscreen_bg = wlr_scene_rect_create(layers[LyrFS], 0, 0, cfg.appearance.fullscreen_bg);
	wlr_scene_node_set_enabled(&m->fullscreen_bg->node, 0);

	/* Adds this to the output layout in the order it was configured.
	 *
	 * The output layout utility automatically adds a wl_output global to the
	 * display, which Wayland clients can see to find out information about the
	 * output (such as DPI, scale factor, manufacturer, etc).
	 */
	m->scene_output = wlr_scene_output_create(scene, wlr_output);
	if (m->m.x == -1 && m->m.y == -1)
		wlr_output_layout_add_auto(output_layout, wlr_output);
	else
		wlr_output_layout_add(output_layout, wlr_output, m->m.x, m->m.y);
}

void
createnotify(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client creates a new toplevel (application window). */
	struct wlr_xdg_toplevel *toplevel = data;
	Client *c = NULL;

	/* Allocate a Client for this surface */
	c = toplevel->base->data = ecalloc(1, sizeof(*c));
	c->surface.xdg = toplevel->base;
	c->ibw = cfg.appearance.inner_border_px;
	c->obw = cfg.appearance.outer_border_px;
	c->bw  = c->ibw + c->obw;

	LISTEN(&toplevel->base->surface->events.commit, &c->commit, commitnotify);
	LISTEN(&toplevel->base->surface->events.map, &c->map, mapnotify);
	LISTEN(&toplevel->base->surface->events.unmap, &c->unmap, unmapnotify);
	LISTEN(&toplevel->events.destroy, &c->destroy, destroynotify);
	LISTEN(&toplevel->events.request_fullscreen, &c->fullscreen, fullscreennotify);
	LISTEN(&toplevel->events.request_maximize, &c->maximize, maximizenotify);
	LISTEN(&toplevel->events.set_title, &c->set_title, updatetitle);
}

void
createpointer(struct wlr_pointer *pointer)
{
	struct libinput_device *device;
	if (wlr_input_device_is_libinput(&pointer->base)
			&& (device = wlr_libinput_get_device_handle(&pointer->base))) {

		if (libinput_device_config_tap_get_finger_count(device)) {
			libinput_device_config_tap_set_enabled(device, cfg.input.tap_to_click);
			libinput_device_config_tap_set_drag_enabled(device, cfg.input.tap_and_drag);
			libinput_device_config_tap_set_drag_lock_enabled(device, cfg.input.drag_lock);
			libinput_device_config_tap_set_button_map(device, cfg.input.tap_button_map);
		}

		if (libinput_device_config_scroll_has_natural_scroll(device))
			libinput_device_config_scroll_set_natural_scroll_enabled(device, cfg.input.natural_scrolling);

		if (libinput_device_config_dwt_is_available(device))
			libinput_device_config_dwt_set_enabled(device, cfg.input.disable_while_typing);

		if (libinput_device_config_left_handed_is_available(device))
			libinput_device_config_left_handed_set(device, cfg.input.left_handed);

		if (libinput_device_config_middle_emulation_is_available(device))
			libinput_device_config_middle_emulation_set_enabled(device, cfg.input.middle_button_emulation);

		if (libinput_device_config_scroll_get_methods(device) != LIBINPUT_CONFIG_SCROLL_NO_SCROLL)
			libinput_device_config_scroll_set_method(device, cfg.input.scroll_method);

		if (libinput_device_config_click_get_methods(device) != LIBINPUT_CONFIG_CLICK_METHOD_NONE)
			libinput_device_config_click_set_method(device, cfg.input.click_method);

		if (libinput_device_config_send_events_get_modes(device))
			libinput_device_config_send_events_set_mode(device, cfg.input.send_events_mode);

		if (libinput_device_config_accel_is_available(device)) {
			libinput_device_config_accel_set_profile(device, cfg.input.accel_profile);
			libinput_device_config_accel_set_speed(device, cfg.input.accel_speed);
		}
	}

	wlr_cursor_attach_input_device(cursor, &pointer->base);
}

void
createpointerconstraint(struct wl_listener *listener, void *data)
{
	PointerConstraint *pointer_constraint = ecalloc(1, sizeof(*pointer_constraint));
	pointer_constraint->constraint = data;
	LISTEN(&pointer_constraint->constraint->events.destroy,
			&pointer_constraint->destroy, destroypointerconstraint);
}

void
createpopup(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client (either xdg-shell or layer-shell)
	 * creates a new popup. */
	struct wlr_xdg_popup *popup = data;
	LISTEN_STATIC(&popup->base->surface->events.commit, commitpopup);
}

void
cursorconstrain(struct wlr_pointer_constraint_v1 *constraint)
{
	if (active_constraint == constraint)
		return;

	if (active_constraint)
		wlr_pointer_constraint_v1_send_deactivated(active_constraint);

	active_constraint = constraint;
	wlr_pointer_constraint_v1_send_activated(constraint);
}

void
cursorframe(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits a frame
	 * event. Frame events are sent after regular pointer events to group
	 * multiple events together. For instance, two axis events may happen at the
	 * same time, in which case a frame event won't be sent in between. */
	/* Notify the client with pointer focus of the frame event. */
	wlr_seat_pointer_notify_frame(seat);
}

void
cursorwarptohint(void)
{
	Client *c = NULL;
	double sx = active_constraint->current.cursor_hint.x;
	double sy = active_constraint->current.cursor_hint.y;

	toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
	if (c && active_constraint->current.cursor_hint.enabled) {
		wlr_cursor_warp(cursor, NULL, sx + c->geom.x + c->bw, sy + c->geom.y + c->bw);
		wlr_seat_pointer_warp(active_constraint->seat, sx, sy);
	}
}

void
destroydecoration(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, destroy_decoration);

	wl_list_remove(&c->destroy_decoration.link);
	wl_list_remove(&c->set_decoration_mode.link);
}

void
destroydragicon(struct wl_listener *listener, void *data)
{
	/* Focus enter isn't sent during drag, so refocus the focused node. */
	focusclient(focustop(selmon), 1);
	motionnotify(0, NULL, 0, 0, 0, 0);
	wl_list_remove(&listener->link);
	free(listener);
}

void
destroyidleinhibitor(struct wl_listener *listener, void *data)
{
	/* `data` is the wlr_surface of the idle inhibitor being destroyed,
	 * at this point the idle inhibitor is still in the list of the manager */
	checkidleinhibitor(wlr_surface_get_root_surface(data));
	wl_list_remove(&listener->link);
	free(listener);
}

void
destroylayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, destroy);

	wl_list_remove(&l->link);
	wl_list_remove(&l->destroy.link);
	wl_list_remove(&l->unmap.link);
	wl_list_remove(&l->surface_commit.link);
	wlr_scene_node_destroy(&l->scene->node);
	wlr_scene_node_destroy(&l->popups->node);
	free(l);
}

void
destroylock(SessionLock *lock, int unlock)
{
	wlr_seat_keyboard_notify_clear_focus(seat);
	if ((locked = !unlock))
		goto destroy;

	wlr_scene_node_set_enabled(&locked_bg->node, 0);

	focusclient(focustop(selmon), 0);
	motionnotify(0, NULL, 0, 0, 0, 0);

destroy:
	wl_list_remove(&lock->new_surface.link);
	wl_list_remove(&lock->unlock.link);
	wl_list_remove(&lock->destroy.link);

	wlr_scene_node_destroy(&lock->scene->node);
	cur_lock = NULL;
	free(lock);
}

void
destroylocksurface(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, destroy_lock_surface);
	struct wlr_session_lock_surface_v1 *surface, *lock_surface = m->lock_surface;

	m->lock_surface = NULL;
	wl_list_remove(&m->destroy_lock_surface.link);

	if (lock_surface->surface != seat->keyboard_state.focused_surface)
		return;

	if (locked && cur_lock && !wl_list_empty(&cur_lock->surfaces)) {
		surface = wl_container_of(cur_lock->surfaces.next, surface, link);
		client_notify_enter(surface->surface, wlr_seat_get_keyboard(seat));
	} else if (!locked) {
		focusclient(focustop(selmon), 1);
	} else {
		wlr_seat_keyboard_clear_focus(seat);
	}
}

void
destroynotify(struct wl_listener *listener, void *data)
{
	/* Called when the xdg_toplevel is destroyed. */
	Client *c = wl_container_of(listener, c, destroy);
	wl_list_remove(&c->destroy.link);
	wl_list_remove(&c->set_title.link);
	wl_list_remove(&c->fullscreen.link);
#ifdef XWAYLAND
	if (c->type != XDGShell) {
		wl_list_remove(&c->activate.link);
		wl_list_remove(&c->associate.link);
		wl_list_remove(&c->configure.link);
		wl_list_remove(&c->dissociate.link);
		wl_list_remove(&c->set_hints.link);
	} else
#endif
	{
		wl_list_remove(&c->commit.link);
		wl_list_remove(&c->map.link);
		wl_list_remove(&c->unmap.link);
		wl_list_remove(&c->maximize.link);
	}
	free(c);
}

void
destroypointerconstraint(struct wl_listener *listener, void *data)
{
	PointerConstraint *pointer_constraint = wl_container_of(listener, pointer_constraint, destroy);

	if (active_constraint == pointer_constraint->constraint) {
		cursorwarptohint();
		active_constraint = NULL;
	}

	wl_list_remove(&pointer_constraint->destroy.link);
	free(pointer_constraint);
}

void
destroysessionlock(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, destroy);
	destroylock(lock, 0);
}

void
destroykeyboardgroup(struct wl_listener *listener, void *data)
{
	KeyboardGroup *group = wl_container_of(listener, group, destroy);
	wl_event_source_remove(group->key_repeat_source);
	wl_list_remove(&group->key.link);
	wl_list_remove(&group->modifiers.link);
	wl_list_remove(&group->destroy.link);
	wlr_keyboard_group_destroy(group->wlr_group);
	free(group);
}

Monitor *
dirtomon(enum wlr_direction dir)
{
	struct wlr_output *next;

	if (!selmon) {
		Monitor *cand;

		wl_list_for_each(cand, &mons, link)
			if (cand->wlr_output->enabled)
				return cand;
		return NULL;
	}
	if (!wlr_output_layout_get(output_layout, selmon->wlr_output))
		return selmon;
	if ((next = wlr_output_layout_adjacent_output(output_layout,
			dir, selmon->wlr_output, selmon->m.x, selmon->m.y)))
		return next->data;
	if ((next = wlr_output_layout_farthest_output(output_layout,
			dir ^ (WLR_DIRECTION_LEFT|WLR_DIRECTION_RIGHT),
			selmon->wlr_output, selmon->m.x, selmon->m.y)))
		return next->data;
	return selmon;
}

void
focusclient(Client *c, int lift)
{
	struct wlr_surface *old = seat->keyboard_state.focused_surface;
	int unused_lx, unused_ly, old_client_type;
	Client *old_c = NULL;
	LayerSurface *old_l = NULL;

	if (locked)
		return;

	/* Raise client in stacking order if requested */
	if (c && lift)
		wlr_scene_node_raise_to_top(&c->scene->node);

	if (c && client_surface(c) == old) {
		/* Already focused, but selmon and the dwindle anchor may
		 * be stale after a view change that kept this client. */
		if (!client_is_unmanaged(c)) {
			selmon = c->mon;
			if (c->mon && !c->isfloating && !c->isfullscreen)
				c->mon->dwindle_focus[current_tag_idx(c->mon)] = c;
		}
		return;
	}

	if ((old_client_type = toplevel_from_wlr_surface(old, &old_c, &old_l)) == XDGShell) {
		struct wlr_xdg_popup *popup, *tmp;
		wl_list_for_each_safe(popup, tmp, &old_c->surface.xdg->popups, link)
			wlr_xdg_popup_destroy(popup);
	}

	/* Put the new client atop the focus stack and select its monitor */
	if (c && !client_is_unmanaged(c)) {
		wl_list_remove(&c->flink);
		wl_list_insert(&fstack, &c->flink);
		selmon = c->mon;
		c->isurgent = 0;

		/* Track focused client for dwindle insertion anchor */
		if (c->mon && !c->isfloating && !c->isfullscreen)
			c->mon->dwindle_focus[current_tag_idx(c->mon)] = c;

		/* Don't change border color if there is an exclusive focus or we are
		 * handling a drag operation */
		if (!exclusive_focus && !seat->drag)
			client_set_border_color(c, cfg.appearance.inner_focus_color, cfg.appearance.outer_focus_color);
	}

	/* Deactivate old client if focus is changing */
	if (old && (!c || client_surface(c) != old)) {
		/* If an overlay is focused, don't focus or activate the client,
		 * but only update its position in fstack to render its border with the focus colors
		 * and focus it after the overlay is closed. */
		if (old_client_type == LayerShell && wlr_scene_node_coords(
					&old_l->scene->node, &unused_lx, &unused_ly)
				&& old_l->layer_surface->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
			return;
		} else if (old_c && old_c == exclusive_focus && client_wants_focus(old_c)) {
			return;
		/* Don't deactivate old client if the new one wants focus, as this causes issues with winecfg
		 * and probably other clients */
		} else if (old_c && !client_is_unmanaged(old_c) && (!c || !client_wants_focus(c))) {
			client_set_border_color(old_c, cfg.appearance.inner_border_color, cfg.appearance.outer_border_color);

			client_activate_surface(old, 0);
		}
	}
	printstatus();

	if (!c) {
		/* With no client, all we have left is to clear focus */
		wlr_seat_keyboard_notify_clear_focus(seat);
		return;
	}

	/* Change cursor surface */
	motionnotify(0, NULL, 0, 0, 0, 0);

	/* Have a client, so focus its top-level wlr_surface */
	client_notify_enter(client_surface(c), wlr_seat_get_keyboard(seat));

	/* Activate the new client */
	client_activate_surface(client_surface(c), 1);
}

void
focusmon(const Arg *arg)
{
	int i = 0, nmons = wl_list_length(&mons);
	if (nmons) {
		do /* don't switch to disabled mons */
			selmon = dirtomon(arg->i);
		while (selmon && !selmon->wlr_output->enabled && i++ < nmons);
	}
	focusclient(focustop(selmon), 1);
}

/* Return the centre point of a client's geometry. */
static void
client_center(Client *c, int *cx, int *cy)
{
	*cx = c->geom.x + c->geom.width  / 2;
	*cy = c->geom.y + c->geom.height / 2;
}

/* focusdir is basically spatial focus in a cardinal direction.
 * arg->i: WLR_DIRECTION_LEFT, RIGHT, UP, DOWN.
 * It finds the nearest tiled visible client whose centre lies in the
 * requested half-plane relative to the focused client's centre */
void
focusdir(const Arg *arg)
{
	Client *c, *best = NULL;
	Client *sel = focustop(selmon);
	int sx, sy, cx, cy;
	double bestdist = 1e18, dist;

	if (!sel || (sel->isfullscreen && !client_has_children(sel)))
		return;

	client_center(sel, &sx, &sy);

	wl_list_for_each(c, &clients, link) {
		if (c == sel || !VISIBLEON(c, selmon) || c->isfloating || c->isfullscreen)
			continue;

		client_center(c, &cx, &cy);

		/* the candidate must be in the requested direction. */
		switch (arg->i) {
		case WLR_DIRECTION_LEFT:  if (cx >= sx) continue; break;
		case WLR_DIRECTION_RIGHT: if (cx <= sx) continue; break;
		case WLR_DIRECTION_UP:    if (cy >= sy) continue; break;
		case WLR_DIRECTION_DOWN:  if (cy <= sy) continue; break;
		default: return;
		}

		dist = (double)(cx - sx) * (cx - sx) + (double)(cy - sy) * (cy - sy);
		if (dist < bestdist) {
			bestdist = dist;
			best = c;
		}
	}

	if (best)
		focusclient(best, 1);
}

/* We probably should change the name of this: it sounds like it
 * will focus the topmost client of this mon, when actually will
 * only return that client */
Client *
focustop(Monitor *m)
{
	Client *c;
	wl_list_for_each(c, &fstack, flink) {
		if (VISIBLEON(c, m))
			return c;
	}
	return NULL;
}

void
fullscreennotify(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, fullscreen);
	setfullscreen(c, client_wants_fullscreen(c));
}

void
gpureset(struct wl_listener *listener, void *data)
{
	struct wlr_renderer *old_drw = drw;
	struct wlr_allocator *old_alloc = alloc;
	struct Monitor *m;
	if (!(drw = wlr_renderer_autocreate(backend)))
		die("couldn't recreate renderer");

	if (!(alloc = wlr_allocator_autocreate(backend, drw)))
		die("couldn't recreate allocator");

	wl_list_remove(&gpu_reset.link);
	wl_signal_add(&drw->events.lost, &gpu_reset);

	wlr_compositor_set_renderer(compositor, drw);

	wl_list_for_each(m, &mons, link) {
		wlr_output_init_render(m->wlr_output, alloc, drw);
	}

	wlr_allocator_destroy(old_alloc);
	wlr_renderer_destroy(old_drw);
}

void
handlesig(int signo)
{
	if (signo == SIGCHLD)
		while (waitpid(-1, NULL, WNOHANG) > 0);
	else if (signo == SIGINT || signo == SIGTERM)
		quit(NULL);
}

/* SIGINT/SIGTERM arrive through the event loop so termination is
 * not restarted behind a blocking poll. */
static int
handlesig_term(int signo, void *data)
{
	(void)signo;
	(void)data;
	quit(NULL);
	return 0;
}


void
inputdevice(struct wl_listener *listener, void *data)
{
	/* This event is raised by the backend when a new input device becomes
	 * available. */
	struct wlr_input_device *device = data;
	uint32_t caps;

	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		createkeyboard(wlr_keyboard_from_input_device(device));
		break;
	case WLR_INPUT_DEVICE_POINTER:
		createpointer(wlr_pointer_from_input_device(device));
		break;
	default:
		break;
	}

	/* We need to let the wlr_seat know what our capabilities are, which is
	 * communiciated to the client. In dwl we always have a cursor, even if
	 * there are no pointer devices, so we always include that capability. */
	caps = WL_SEAT_CAPABILITY_POINTER;
	if (!wl_list_empty(&kb_group->wlr_group->devices))
		caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	wlr_seat_set_capabilities(seat, caps);
}

/* dispatch_action maps a CfgKeybind/CfgButton action string to the
 * corresponding compositor function and calls it. args[0] is used where
 * needed (spawn argv, tag mask, direction, etc). */
static void
dispatch_action(const char *action, const char (*args)[CFG_MAX_STRLEN], int nargs)
{
	Arg arg = {0};
	const char *a0 = nargs > 0 ? args[0] : NULL;

	if (!strcmp(action, "spawn")) {
		/* Build a NULL-terminated argv on the stack.
		 * CFG_MAX_ARGS is 16, which is plenty. */
		const char *argv[CFG_MAX_ARGS + 1];
		int i;
		for (i = 0; i < nargs && i < CFG_MAX_ARGS; i++)
			argv[i] = args[i];
		argv[i] = NULL;
		arg.v = argv;
		spawn(&arg);
		return;
	}
	if (!strcmp(action, "killclient"))     { killclient(NULL);        return; }
	if (!strcmp(action, "togglefloating")) { togglefloating(NULL);    return; }
	if (!strcmp(action, "togglefullscreen")){ togglefullscreen(NULL); return; }
	if (!strcmp(action, "togglegaps"))     { togglegaps(NULL);        return; }
	if (!strcmp(action, "quit"))           { quit(NULL);              return; }

	if (!strcmp(action, "view")) {
		if (a0 && strcmp(a0, "all") == 0) arg.ui = ~0u;
		else if (a0)                       arg.ui = (uint32_t)atoi(a0);
		view(&arg);
		return;
	}
	if (!strcmp(action, "toggleview")) {
		if (a0) arg.ui = (uint32_t)atoi(a0);
		toggleview(&arg);
		return;
	}
	if (!strcmp(action, "tag")) {
		if (a0) arg.ui = (uint32_t)atoi(a0);
		tag(&arg);
		return;
	}
	if (!strcmp(action, "toggletag")) {
		if (a0) arg.ui = (uint32_t)atoi(a0);
		toggletag(&arg);
		return;
	}

	if (!strcmp(action, "focusdir")) {
		if      (a0 && !strcmp(a0, "left"))  arg.i = WLR_DIRECTION_LEFT;
		else if (a0 && !strcmp(a0, "right")) arg.i = WLR_DIRECTION_RIGHT;
		else if (a0 && !strcmp(a0, "up"))    arg.i = WLR_DIRECTION_UP;
		else if (a0 && !strcmp(a0, "down"))  arg.i = WLR_DIRECTION_DOWN;
		focusdir(&arg);
		return;
	}
	if (!strcmp(action, "swapdir")) {
		if      (a0 && !strcmp(a0, "left"))  arg.i = WLR_DIRECTION_LEFT;
		else if (a0 && !strcmp(a0, "right")) arg.i = WLR_DIRECTION_RIGHT;
		else if (a0 && !strcmp(a0, "up"))    arg.i = WLR_DIRECTION_UP;
		else if (a0 && !strcmp(a0, "down"))  arg.i = WLR_DIRECTION_DOWN;
		swapdir(&arg);
		return;
	}
	if (!strcmp(action, "focusmon")) {
		if      (a0 && !strcmp(a0, "left"))  arg.i = WLR_DIRECTION_LEFT;
		else if (a0 && !strcmp(a0, "right")) arg.i = WLR_DIRECTION_RIGHT;
		focusmon(&arg);
		return;
	}
	if (!strcmp(action, "setlayout")) {
		/* arg is index into layouts[]; "0" = floating, "1" = dwindle and so 
		 * on and so forth */

		if (a0) arg.ui = (uint32_t)atoi(a0);
		setlayout(&arg);
		return;
	}
	if (!strcmp(action, "tagmon")) {
		if      (a0 && !strcmp(a0, "left"))  arg.i = WLR_DIRECTION_LEFT;
		else if (a0 && !strcmp(a0, "right")) arg.i = WLR_DIRECTION_RIGHT;
		tagmon(&arg);
		return;
	}
	if (!strcmp(action, "moveresize")) {
		if      (a0 && !strcmp(a0, "move"))   arg.ui = CurMove;
		else if (a0 && !strcmp(a0, "resize")) arg.ui = CurResize;
		moveresize(&arg);
		return;
	}
	if (!strcmp(action, "chvt")) {
		if (a0) arg.ui = (uint32_t)atoi(a0);
		chvt(&arg);
		return;
	}

	fprintf(stderr, "vindle: unknown action '%s'\n", action);
}

static const CfgKeybind *
matchbind(uint32_t mods, xkb_keysym_t sym)
{
	for (int i = 0; i < cfg.nkeybinds; i++) {
		const CfgKeybind *k = &cfg.keybinds[i];
		if (CLEANMASK(mods) == CLEANMASK(k->mods)
				&& xkb_keysym_to_lower(sym) == xkb_keysym_to_lower(k->key))
			return k;
	}
	return NULL;
}

int
keybinding(uint32_t mods, xkb_keysym_t sym)
{
	const CfgKeybind *k = matchbind(mods, sym);
	if (k) {
		dispatch_action(k->action, k->args, k->nargs);
		return 1;
	}
	return 0;
}

void
keypress(struct wl_listener *listener, void *data)
{
	int i;
	/* This event is raised when a key is pressed or released. */
	KeyboardGroup *group = wl_container_of(listener, group, key);
	struct wlr_keyboard_key_event *event = data;

	/* Translate libinput keycode -> xkbcommon */
	uint32_t keycode = event->keycode + 8;
	/* Get a list of keysyms based on the keymap for this keyboard */
	const xkb_keysym_t *syms;
	int nsyms = xkb_state_key_get_syms(
			group->wlr_group->keyboard.xkb_state, keycode, &syms);

	/*
	 * Also get the base-level (unshifted) keysyms for this key
	 * This is necessary for binds like { mods={"logo","shift"}, key="1" }:
	 * when Shift is held, xkb_state_key_get_syms returns "exclam" (0x21),
	 * not "1" (0x31), so the config match would silently fail
	 * Querying level 0 of the active layout gives it the unshifted sym
	 * regardless of modifier state, which matches what the user wrote in 
	 * the config 
	 */
	const xkb_keysym_t *base_syms;
	struct xkb_keymap *keymap =
		xkb_state_get_keymap(group->wlr_group->keyboard.xkb_state);
	xkb_layout_index_t active_layout =
		xkb_state_key_get_layout(
			group->wlr_group->keyboard.xkb_state, keycode);
	int base_nsyms = xkb_keymap_key_get_syms_by_level(
			keymap,
			keycode,
			active_layout,
			0, /* level 0 = unshifted */
			&base_syms);

	/*
	 * Layout-independent fallback for multi-layout keymaps
	 * (e.g. "us,ru" or "ru,us"): binds are written in Latin
	 * ("q", "d", "Return"), but with the "ru" group active xkb returns
	 * Cyrillic syms both for the state-aware and the base-level query
	 * above. Querying level 0 of every OTHER layout yields the Latin sym
	 * of the same physical key regardless of group order, so Logo+q etc.
	 * keep working whatever group is active. xkb caps at 4 groups.
	 */
#define VINDLE_MAX_FB_LAYOUTS 4
	const xkb_keysym_t *fb_syms[VINDLE_MAX_FB_LAYOUTS];
	int fb_nsyms[VINDLE_MAX_FB_LAYOUTS];
	int fb_n = 0;
	{
		xkb_layout_index_t nlayouts =
			xkb_keymap_num_layouts(keymap);
		for (xkb_layout_index_t li = 0;
				li < nlayouts && fb_n < VINDLE_MAX_FB_LAYOUTS; li++) {
			int n;
			if (li == active_layout)
				continue;
			n = xkb_keymap_key_get_syms_by_level(
					keymap, keycode, li, 0, &fb_syms[fb_n]);
			if (n > 0)
				fb_nsyms[fb_n++] = n;
		}
	}

	int handled = 0;
	uint32_t mods = wlr_keyboard_get_modifiers(&group->wlr_group->keyboard);

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	if (session && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		for (i = 0; i < nsyms; i++) {
			if (syms[i] >= XKB_KEY_XF86Switch_VT_1 &&
					syms[i] <= XKB_KEY_XF86Switch_VT_12) {
				wlr_session_change_vt(session,
						syms[i] - XKB_KEY_XF86Switch_VT_1 + 1);
				return;
			}
		}
		for (i = 0; i < base_nsyms; i++) {
			if (base_syms[i] >= XKB_KEY_XF86Switch_VT_1 &&
					base_syms[i] <= XKB_KEY_XF86Switch_VT_12) {
				wlr_session_change_vt(session,
						base_syms[i] - XKB_KEY_XF86Switch_VT_1 + 1);
				return;
			}
		}
	}

	 /* Try state-aware syms first, then base syms (catches shifted digit binds),
	  * then other-layout level-0 syms (catches Latin binds while a
	  * non-Latin group is active, whatever the group order). */
	if (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		const xkb_keysym_t *repeat_syms = NULL;
		int repeat_nsyms = 0;
		int f;
		for (i = 0; i < nsyms; i++) {
			int h = keybinding(mods, syms[i]);
			handled = h || handled;
			if (h && !repeat_syms) { repeat_syms = syms; repeat_nsyms = nsyms; }
		}
		if (!handled) {
			for (i = 0; i < base_nsyms; i++) {
				int h = keybinding(mods, base_syms[i]);
				handled = h || handled;
				if (h && !repeat_syms) { repeat_syms = base_syms; repeat_nsyms = base_nsyms; }
			}
		}
		for (f = 0; f < fb_n && !handled; f++) {
			for (i = 0; i < fb_nsyms[f]; i++) {
				int h = keybinding(mods, fb_syms[f][i]);
				handled = h || handled;
				if (h && !repeat_syms) { repeat_syms = fb_syms[f]; repeat_nsyms = fb_nsyms[f]; }
			}
		}
		if (handled && group->wlr_group->keyboard.repeat_info.delay > 0 && repeat_syms) {
			group->mods = mods;
			group->keysyms = repeat_syms;
			group->nsyms = repeat_nsyms;
			wl_event_source_timer_update(group->key_repeat_source,
					group->wlr_group->keyboard.repeat_info.delay);
		} else if (!handled) {
			/* Skip the disarm syscall when no repeat was armed. */
			if (group->nsyms)
				wl_event_source_timer_update(group->key_repeat_source, 0);
			group->nsyms = 0;
		}
	} else {
		if (group->nsyms)
			wl_event_source_timer_update(group->key_repeat_source, 0);
		group->nsyms = 0;
	}

	if (handled)
		return;

	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	/* Pass unhandled keycodes along to the client. */
	wlr_seat_keyboard_notify_key(seat, event->time_msec,
			event->keycode, event->state);
}

void
keypressmod(struct wl_listener *listener, void *data)
{
	/* This event is raised when a modifier key, such as shift or alt, is
	 * pressed. We simply communicate this to the client. */
	KeyboardGroup *group = wl_container_of(listener, group, modifiers);

	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	/* Send modifiers to the client. */
	wlr_seat_keyboard_notify_modifiers(seat,
			&group->wlr_group->keyboard.modifiers);
}

int
keyrepeat(void *data)
{
	KeyboardGroup *group = data;
	int i;

	/* Repeat must stop at the lock screen, not dispatch behind it. */
	if (locked) {
		wl_event_source_timer_update(group->key_repeat_source, 0);
		return 0;
	}
	if (!group->nsyms || group->wlr_group->keyboard.repeat_info.rate <= 0)
		return 0;

	wl_event_source_timer_update(group->key_repeat_source,
			1000 / group->wlr_group->keyboard.repeat_info.rate);

	for (i = 0; i < group->nsyms; i++) {
		/* All binds repeat while held, including spawn. */
		keybinding(group->mods, group->keysyms[i]);
	}

	return 0;
}

void
killclient(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		client_send_close(sel);
}

void
locksession(struct wl_listener *listener, void *data)
{
	struct wlr_session_lock_v1 *session_lock = data;
	SessionLock *lock;
	wlr_scene_node_set_enabled(&locked_bg->node, 1);
	if (cur_lock) {
		wlr_session_lock_v1_destroy(session_lock);
		return;
	}
	lock = session_lock->data = ecalloc(1, sizeof(*lock));
	focusclient(NULL, 0);

	lock->scene = wlr_scene_tree_create(layers[LyrBlock]);
	cur_lock = lock->lock = session_lock;
	locked = 1;

	LISTEN(&session_lock->events.new_surface, &lock->new_surface, createlocksurface);
	LISTEN(&session_lock->events.destroy, &lock->destroy, destroysessionlock);
	LISTEN(&session_lock->events.unlock, &lock->unlock, unlocksession);

	wlr_session_lock_v1_send_locked(session_lock);
}

void
mapnotify(struct wl_listener *listener, void *data)
{
	/* Called when the surface is mapped, or ready to display on-screen. */
	Client *p = NULL;
	Client *w, *c = wl_container_of(listener, c, map);
	Monitor *m;
	int i;

	/* Create scene tree for this client and its border */
	c->scene = client_surface(c)->data = wlr_scene_tree_create(layers[LyrTile]);
	/* Enabled later by a call to arrange() */
	wlr_scene_node_set_enabled(&c->scene->node, client_is_unmanaged(c));
	c->scene_surface = c->type == XDGShell
			? wlr_scene_xdg_surface_create(c->scene, c->surface.xdg)
			: wlr_scene_subsurface_tree_create(c->scene, client_surface(c));
	c->scene->node.data = c->scene_surface->node.data = c;

	client_get_geometry(c, &c->geom);

	/* Handle unmanaged clients first so we can return prior create borders */
	if (client_is_unmanaged(c)) {
		/* Unmanaged clients always are floating */
		wlr_scene_node_reparent(&c->scene->node, layers[LyrFloat]);
		wlr_scene_node_set_position(&c->scene->node, c->geom.x, c->geom.y);
		client_set_size(c, c->geom.width, c->geom.height);
		if (client_wants_focus(c)) {
			focusclient(c, 1);
			exclusive_focus = c;
		}
		goto unset_fullscreen;
	}

	for (i = 0; i < 4; i++) {
		c->inner_border[i] = wlr_scene_rect_create(c->scene, 0, 0,
				c->isurgent ? cfg.appearance.inner_urgent_color : cfg.appearance.inner_border_color);
		c->inner_border[i]->node.data = c;

		c->outer_border[i] = wlr_scene_rect_create(c->scene, 0, 0,
				c->isurgent ? cfg.appearance.outer_urgent_color : cfg.appearance.outer_border_color);
		c->outer_border[i]->node.data = c;
	}

	/* Initialize client geometry with room for border */
	client_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT);
	c->geom.width += 2 * c->bw;
	c->geom.height += 2 * c->bw;

	/* Insert this client into client lists. */
	wl_list_insert(&clients, &c->link);
	wl_list_insert(&fstack, &c->flink);

	/* the first resize of a fresh window runs the open animation */
	if (cfg.animations.enabled && cfg.animations.open_type != CFG_ANIM_NONE)
		c->anim_pending_open = 1;

	/* Set initial monitor, tags, floating status, and focus:
	 * we always consider floating, clients that have parent and thus
	 * we set the same tags and monitor as its parent.
	 * If there is no parent, apply rules */
	if ((p = client_get_parent(c))) {
		c->isfloating = 1;
		setmon(c, p->mon, p->tags);
	} else {
		applyrules(c);
	}
	printstatus();

unset_fullscreen:
	m = c->mon ? c->mon : xytomon(c->geom.x, c->geom.y);
	wl_list_for_each(w, &clients, link) {
		if (w != c && w != p && w->isfullscreen && m == w->mon && (w->tags & c->tags))
			setfullscreen(w, 0);
	}
}

void
maximizenotify(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client would like to maximize itself,
	 * typically because the user clicked on the maximize button on
	 * client-side decorations. vindle doesn't support maximization, but
	 * to conform to xdg-shell protocol we still must send a configure.
	 * Since xdg-shell protocol v5 we should ignore request of unsupported
	 * capabilities, just schedule a empty configure when the client uses <5
	 * protocol version
	 * wlr_xdg_surface_schedule_configure() is used to send an empty reply. */
	Client *c = wl_container_of(listener, c, maximize);
	if (c->surface.xdg->initialized
			&& wl_resource_get_version(c->surface.xdg->toplevel->resource)
					<  XDG_TOPLEVEL_STATE_TILED_BOTTOM_SINCE_VERSION)
		wlr_xdg_surface_schedule_configure(c->surface.xdg);
}


void
motionabsolute(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits an _absolute_
	 * motion event, from 0..1 on each axis. This happens, for example, when
	 * wlroots is running under a Wayland window rather than KMS+DRM, and you
	 * move the mouse over the window. You could enter the window from any edge,
	 * so we have to warp the mouse there. Also, some hardware emits these events. */
	struct wlr_pointer_motion_absolute_event *event = data;
	double lx, ly, dx, dy;

	if (!event->time_msec) /* this is 0 with virtual pointers */
		wlr_cursor_warp_absolute(cursor, &event->pointer->base, event->x, event->y);

	wlr_cursor_absolute_to_layout_coords(cursor, &event->pointer->base, event->x, event->y, &lx, &ly);
	dx = lx - cursor->x;
	dy = ly - cursor->y;
	motionnotify(event->time_msec, &event->pointer->base, dx, dy, dx, dy);
}

void
motionnotify(uint32_t time, struct wlr_input_device *device, double dx, double dy,
		double dx_unaccel, double dy_unaccel)
{
	double sx = 0, sy = 0, sx_confined, sy_confined;
	Client *c = NULL, *w = NULL;
	LayerSurface *l = NULL;
	struct wlr_surface *surface = NULL;
	struct wlr_pointer_constraint_v1 *constraint;

	/* Find the client under the pointer and send the event along. */
	xytonode(cursor->x, cursor->y, &surface, &c, NULL, &sx, &sy);

	if (cursor_mode == CurPressed && !seat->drag
			&& surface != seat->pointer_state.focused_surface
			&& toplevel_from_wlr_surface(seat->pointer_state.focused_surface, &w, &l) >= 0) {
		c = w;
		surface = seat->pointer_state.focused_surface;
		sx = cursor->x - (l ? l->scene->node.x : w->geom.x);
		sy = cursor->y - (l ? l->scene->node.y : w->geom.y);
	}

	/* time is 0 in internal calls meant to restore pointer focus. */
	if (time) {
		wlr_relative_pointer_manager_v1_send_relative_motion(
				relative_pointer_mgr, seat, (uint64_t)time * 1000,
				dx, dy, dx_unaccel, dy_unaccel);

		wl_list_for_each(constraint, &pointer_constraints->constraints, link)
			cursorconstrain(constraint);

		if (active_constraint && cursor_mode != CurResize && cursor_mode != CurMove) {
			toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
			if (c && active_constraint->surface == seat->pointer_state.focused_surface) {
				sx = cursor->x - c->geom.x - c->bw;
				sy = cursor->y - c->geom.y - c->bw;
				if (wlr_region_confine(&active_constraint->region, sx, sy,
						sx + dx, sy + dy, &sx_confined, &sy_confined)) {
					dx = sx_confined - sx;
					dy = sy_confined - sy;
				}

				if (active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED)
					return;
			}
		}

		wlr_cursor_move(cursor, device, dx, dy);
		wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

		if (cfg.sloppyfocus)
			selmon = xytomon(cursor->x, cursor->y);
	}

	/* Update drag icon's position */
	wlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x), (int)round(cursor->y));

	/* If we are currently grabbing the mouse, handle and return */
	if (cursor_mode == CurMove) {
		/* Move the grabbed client to the new position. */
		resize(grabc, (struct wlr_box){.x = (int)round(cursor->x) - grabcx, .y = (int)round(cursor->y) - grabcy,
			.width = grabc->geom.width, .height = grabc->geom.height}, 1);
		return;
	} else if (cursor_mode == CurResize) {
		resize(grabc, (struct wlr_box){.x = grabc->geom.x, .y = grabc->geom.y,
			.width = (int)round(cursor->x) - grabc->geom.x, .height = (int)round(cursor->y) - grabc->geom.y}, 1);
		return;
	}

	/* If there's no client surface under the cursor, set the cursor image to a
	 * default. This is what makes the cursor image appear when you move it
	 * off of a client or over its border. */
	if (!surface && !seat->drag)
		wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

	pointerfocus(c, surface, sx, sy, time);
}

void
motionrelative(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits a _relative_
	 * pointer motion event (i.e. a delta) */
	struct wlr_pointer_motion_event *event = data;
	/* The cursor doesn't move unless we tell it to. The cursor automatically
	 * handles constraining the motion to the output layout, as well as any
	 * special configuration applied for the specific input device which
	 * generated the event. You can pass NULL for the device if you want to move
	 * the cursor around without any input. */
	motionnotify(event->time_msec, &event->pointer->base, event->delta_x, event->delta_y,
			event->unaccel_dx, event->unaccel_dy);
}

void
moveresize(const Arg *arg)
{
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	xytonode(cursor->x, cursor->y, NULL, &grabc, NULL, NULL, NULL);
	if (!grabc || client_is_unmanaged(grabc) || grabc->isfullscreen)
		return;

	/* Float the window and tell motionnotify to grab it */
	setfloating(grabc, 1);
	switch (cursor_mode = arg->ui) {
	case CurMove:
		grabcx = (int)round(cursor->x) - grabc->geom.x;
		grabcy = (int)round(cursor->y) - grabc->geom.y;
		wlr_cursor_set_xcursor(cursor, cursor_mgr, "all-scroll");
		break;
	case CurResize:
		/* Doesn't work for X11 output - the next absolute motion event
		 * returns the cursor to where it started */
		wlr_cursor_warp_closest(cursor, NULL,
				grabc->geom.x + grabc->geom.width,
				grabc->geom.y + grabc->geom.height);
		wlr_cursor_set_xcursor(cursor, cursor_mgr, "se-resize");
		break;
	}
}

void
outputmgrapply(struct wl_listener *listener, void *data)
{
	struct wlr_output_configuration_v1 *config = data;
	outputmgrapplyortest(config, 0);
}

void
outputmgrapplyortest(struct wlr_output_configuration_v1 *config, int test)
{
	/*
	 * Called when a client such as wlr-randr requests a change in output
	 * configuration. This is only one way that the layout can be changed,
	 * so any Monitor information should be updated by updatemons() after an
	 * output_layout.change event, not here.
	 */
	struct wlr_output_configuration_head_v1 *config_head;
	int ok = 1;

	wl_list_for_each(config_head, &config->heads, link) {
		struct wlr_output *wlr_output = config_head->state.output;
		Monitor *m = wlr_output->data;
		struct wlr_output_state state;

		/* Ensure displays previously disabled by wlr-output-power-management-v1
		 * are properly handled*/
		m->asleep = 0;

		wlr_output_state_init(&state);
		wlr_output_state_set_enabled(&state, config_head->state.enabled);
		if (!config_head->state.enabled)
			goto apply_or_test;

		if (config_head->state.mode)
			wlr_output_state_set_mode(&state, config_head->state.mode);
		else
			wlr_output_state_set_custom_mode(&state,
					config_head->state.custom_mode.width,
					config_head->state.custom_mode.height,
					config_head->state.custom_mode.refresh);

		wlr_output_state_set_transform(&state, config_head->state.transform);
		wlr_output_state_set_scale(&state, config_head->state.scale);
		wlr_output_state_set_adaptive_sync_enabled(&state,
				config_head->state.adaptive_sync_enabled);

apply_or_test:
		ok &= test ? wlr_output_test_state(wlr_output, &state)
				: wlr_output_commit_state(wlr_output, &state);

		/* Don't move monitors if position wouldn't change. This avoids
		 * wlroots marking the output as manually configured.
		 * wlr_output_layout_add does not like disabled outputs */
		if (!test && wlr_output->enabled && (m->m.x != config_head->state.x || m->m.y != config_head->state.y))
			wlr_output_layout_add(output_layout, wlr_output,
					config_head->state.x, config_head->state.y);

		wlr_output_state_finish(&state);
	}

	if (ok)
		wlr_output_configuration_v1_send_succeeded(config);
	else
		wlr_output_configuration_v1_send_failed(config);
	wlr_output_configuration_v1_destroy(config);

	updatemons(NULL, NULL);
}

void
outputmgrtest(struct wl_listener *listener, void *data)
{
	struct wlr_output_configuration_v1 *config = data;
	outputmgrapplyortest(config, 1);
}

void
pointerfocus(Client *c, struct wlr_surface *surface, double sx, double sy,
		uint32_t time)
{
	struct timespec now;

	if (surface != seat->pointer_state.focused_surface &&
			cfg.sloppyfocus && time && c && !client_is_unmanaged(c))
		focusclient(c, 0);

	/* If surface is NULL, clear pointer focus */
	if (!surface) {
		wlr_seat_pointer_notify_clear_focus(seat);
		return;
	}

	if (!time) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		time = now.tv_sec * 1000 + now.tv_nsec / 1000000;
	}

	/* Let the client know that the mouse cursor has entered one
	 * of its surfaces, and make keyboard focus follow if desired.
	 * wlroots makes this a no-op if surface is already focused */
	wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
	wlr_seat_pointer_notify_motion(seat, time, sx, sy);
}

void
printstatus(void)
{
	Monitor *m = NULL;
	Client *c;
	uint32_t occ, urg, sel;

	wl_list_for_each(m, &mons, link) {
		occ = urg = 0;
		wl_list_for_each(c, &clients, link) {
			if (c->mon != m)
				continue;
			occ |= c->tags;
			if (c->isurgent)
				urg |= c->tags;
		}
		if ((c = focustop(m))) {
			printf("%s title %s\n", m->wlr_output->name, client_get_title(c));
			printf("%s appid %s\n", m->wlr_output->name, client_get_appid(c));
			printf("%s fullscreen %d\n", m->wlr_output->name, c->isfullscreen);
			printf("%s floating %d\n", m->wlr_output->name, c->isfloating);
			sel = c->tags;
		} else {
			printf("%s title \n", m->wlr_output->name);
			printf("%s appid \n", m->wlr_output->name);
			printf("%s fullscreen \n", m->wlr_output->name);
			printf("%s floating \n", m->wlr_output->name);
			sel = 0;
		}

		printf("%s selmon %u\n", m->wlr_output->name, m == selmon);
		printf("%s tags %"PRIu32" %"PRIu32" %"PRIu32" %"PRIu32"\n",
			m->wlr_output->name, occ, m->tagset[m->seltags], sel, urg);
		printf("%s layout %s\n", m->wlr_output->name, m->ltsymbol);
		ext_workspace_printstatus(m);
	}
	fflush(stdout);
	ipc_printstatus();
}

void
powermgrsetmode(struct wl_listener *listener, void *data)
{
	struct wlr_output_power_v1_set_mode_event *event = data;
	struct wlr_output_state state = {0};
	Monitor *m = event->output->data;

	if (!m)
		return;

	m->gamma_lut_changed = 1; /* Reapply gamma LUT when re-enabling the output */
	wlr_output_state_set_enabled(&state, event->mode);
	wlr_output_commit_state(m->wlr_output, &state);

	m->asleep = !event->mode;
	updatemons(NULL, NULL);
}

void
quit(const Arg *arg)
{
	if (dpy)
		wl_display_terminate(dpy);
}

void
rendermon(struct wl_listener *listener, void *data)
{
	/* This function is called every time an output is ready to display a frame,
	 * generally at the output's refresh rate (e.g. 60Hz). */
	Monitor *m = wl_container_of(listener, m, frame);
	Client *c;
	struct wlr_output_state pending = {0};
	struct timespec now;
	int animating = 0, resizing = 0;

	/* Step animations first so this frame already shows the new state,
	 * and fold in the outstanding-resize test in the same pass. */
	{
		uint32_t nowms = cfg.animations.enabled ? now_ms() : 0;
		int was_animating = mon_animating(m);

		wl_list_for_each(c, &clients, link) {
			if (cfg.animations.enabled && c->anim_running && c->mon == m)
				animating |= anim_step(c, nowms);
			if (!resizing && c->resize && !c->isfloating &&
			    client_is_rendered_on_mon(c, m) && !client_is_stopped(c))
				resizing = 1;
		}
		if (cfg.animations.enabled)
			animating |= fadeouts_step(m, nowms);
		/* Restore the backdrop suppressed during the animation. */
		if (was_animating && !mon_animating(m)) {
			Client *top = focustop(m);

			wlr_scene_node_set_enabled(&m->fullscreen_bg->node,
					top && top->isfullscreen);
		}
	}

	/* Render if no XDG clients have an outstanding resize and are visible on
	 * this monitor. While animating (or dragging) frames keep flowing,
	 * otherwise the output would stop presenting and the tween could
	 * not tick. */
	if (resizing && !animating && !grabc && !cfg.animations.enabled)
		goto skip;

	wlr_scene_output_commit(m->scene_output, NULL);

skip:
	/* Let clients know a frame has been rendered */
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(m->scene_output, &now);
	wlr_output_state_finish(&pending);

	if (animating)
		wlr_output_schedule_frame(m->wlr_output);
}

void
requestdecorationmode(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_decoration_mode);
	if (c->surface.xdg->initialized)
		wlr_xdg_toplevel_decoration_v1_set_mode(c->decoration,
				WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

void
requeststartdrag(struct wl_listener *listener, void *data)
{
	struct wlr_seat_request_start_drag_event *event = data;

	if (wlr_seat_validate_pointer_grab_serial(seat, event->origin,
			event->serial))
		wlr_seat_start_pointer_drag(seat, event->drag, event->serial);
	else
		wlr_data_source_destroy(event->drag->source);
}

void
requestmonstate(struct wl_listener *listener, void *data)
{
	struct wlr_output_event_request_state *event = data;
	wlr_output_commit_state(event->output, event->state);
	updatemons(NULL, NULL);
}

/* Animations. Clients are configured once at their final size and only
 * the scene graph moves between boxes, so clients never repaint per
 * frame. Geometry eases along a baked cubic bezier (257 points:
 * fine enough that the piecewise linear interpolation between LUT
 * nodes does not show as micro stutter). Opacity fades use the same
 * eased value as the geometry, so colour and movement arrive together
 * instead of drifting apart. Retargets shorten proportionally to
 * the remaining distance, which keeps chained moves at a steady
 * speed instead of restarting the full duration each time, and ease
 * from the curve's midpoint rather than its slow start so the
 * window does not visibly stall for an instant before resuming. */

static uint32_t
now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

#define ANIM_LUT_N 257
static float anim_lut_x[ANIM_LUT_N], anim_lut_y[ANIM_LUT_N];

static void
anim_curve_init(void)
{
	float x1 = cfg.animations.curve[0], y1 = cfg.animations.curve[1];
	float x2 = cfg.animations.curve[2], y2 = cfg.animations.curve[3];
	int i;

	/* CSS rule: x control points inside [0, 1] keep x(t) monotone,
	 * which the lookup below relies on */
	x1 = MIN(MAX(x1, 0.0f), 1.0f);
	x2 = MIN(MAX(x2, 0.0f), 1.0f);

	for (i = 0; i < ANIM_LUT_N; i++) {
		float t = (float)i / (ANIM_LUT_N - 1);
		float u = 1.0f - t;
		anim_lut_x[i] = 3.0f * u * u * t * x1 + 3.0f * u * t * t * x2 + t * t * t;
		anim_lut_y[i] = 3.0f * u * u * t * y1 + 3.0f * u * t * t * y2 + t * t * t;
	}
}

static float
anim_ease(float x)
{
	int lo = 0, hi = ANIM_LUT_N - 1;

	if (x <= 0.0f)
		return 0.0f;
	if (x >= 1.0f)
		return 1.0f;
	/* binary search the segment, then interpolate y inside it */
	while (hi - lo > 1) {
		int mid = (lo + hi) / 2;
		if (anim_lut_x[mid] <= x)
			lo = mid;
		else
			hi = mid;
	}
	float span = anim_lut_x[hi] - anim_lut_x[lo];
	float f = span > 0.0f ? (x - anim_lut_x[lo]) / span : 0.0f;
	return anim_lut_y[lo] + (anim_lut_y[hi] - anim_lut_y[lo]) * f;
}

/* anim_target() always restarts a retargeted tween from the box
 * currently on screen, so position never jumps. But most easing
 * curves start out nearly flat, so restarting one at x=0 makes a
 * window that was already moving look like it stalls for an instant
 * before picking back up again - most visible when windows keep
 * retargeting in quick succession, e.g. during a tiling reflow.
 * Entering the curve from its midpoint instead starts in its
 * steepest region, which keeps the handoff looking continuous. The
 * result is rescaled so it still runs from 0 to 1 over the tween. */
static float
anim_ease_retarget(float x)
{
	float base = anim_ease(0.5f);
	float span = 1.0f - base;

	if (span < 0.1f)
		return anim_ease(x);
	return (anim_ease(0.5f + x * 0.5f) - base) / span;
}

static void
anim_kick(Monitor *m)
{
	if (m && m->wlr_output->enabled)
		wlr_output_schedule_frame(m->wlr_output);
}

static void
scene_buffer_set_opacity_iter(struct wlr_scene_buffer *buf, int sx, int sy,
		void *data)
{
	wlr_scene_buffer_set_opacity(buf, *(float *)data);
}

static void
client_set_tree_opacity(Client *c, float o)
{
	wlr_scene_node_for_each_buffer(&c->scene->node,
			scene_buffer_set_opacity_iter, &o);
}

static void
client_border_alpha(Client *c, float a)
{
	float col[4];
	int i, j;

	if (!c->inner_border[0])
		return;
	for (i = 0; i < 4; i++) {
		for (j = 0; j < 4; j++)
			col[j] = c->inner_col[j];
		col[3] *= a;
		wlr_scene_rect_set_color(c->inner_border[i], col);
		for (j = 0; j < 4; j++)
			col[j] = c->outer_col[j];
		col[3] *= a;
		wlr_scene_rect_set_color(c->outer_border[i], col);
	}
}

static void
scale_surface_iter(struct wlr_scene_buffer *buf, int sx, int sy, void *data)
{
	struct { int w, h; } *sz = data;
	wlr_scene_buffer_set_dest_size(buf, sz->w, sz->h);
}

/* Draw the client tree at box b: scene position, surface offset and the
 * eight border rectangles. resize() calls this with c->geom, the
 * animation ticker with the interpolated box. */
static void
client_draw_box(Client *c, const struct wlr_box *b)
{
	unsigned int ib = c->ibw, ob = c->obw;
	int w = b->width, h = b->height;
	struct { int w, h; } sz = {
		MAX(1, w - 2 * (int)c->bw),
		MAX(1, h - 2 * (int)c->bw),
	};

	wlr_scene_node_set_position(&c->scene->node, b->x, b->y);
	wlr_scene_node_set_position(&c->scene_surface->node, c->bw, c->bw);
	/* Keep the content attached to the (possibly animated) border box by
	 * scaling the surface to the current box size instead of leaving it
	 * at the final configured size while only the borders move. */
	wlr_scene_node_for_each_buffer(&c->scene_surface->node, scale_surface_iter, &sz);
	c->anim_last = *b;

	if (!c->inner_border[0])
		return;

	wlr_scene_rect_set_size(c->inner_border[0], MAX(1, w - 2 * (int)ob), (int)ib);
	wlr_scene_node_set_position(&c->inner_border[0]->node, ob, ob);
	wlr_scene_rect_set_size(c->inner_border[1], MAX(1, w - 2 * (int)ob), (int)ib);
	wlr_scene_node_set_position(&c->inner_border[1]->node, ob, MAX(0, h - (int)ob - (int)ib));
	wlr_scene_rect_set_size(c->inner_border[2], (int)ib, MAX(1, h - 2 * (int)ob));
	wlr_scene_node_set_position(&c->inner_border[2]->node, ob, ob);
	wlr_scene_rect_set_size(c->inner_border[3], (int)ib, MAX(1, h - 2 * (int)ob));
	wlr_scene_node_set_position(&c->inner_border[3]->node, MAX(0, w - (int)ob - (int)ib), ob);

	wlr_scene_rect_set_size(c->outer_border[0], MAX(1, w), (int)ob);
	wlr_scene_node_set_position(&c->outer_border[0]->node, 0, 0);
	wlr_scene_rect_set_size(c->outer_border[1], MAX(1, w), (int)ob);
	wlr_scene_node_set_position(&c->outer_border[1]->node, 0, MAX(0, h - (int)ob));
	wlr_scene_rect_set_size(c->outer_border[2], (int)ob, MAX(1, h - 2 * (int)ob));
	wlr_scene_node_set_position(&c->outer_border[2]->node, 0, ob);
	wlr_scene_rect_set_size(c->outer_border[3], (int)ob, MAX(1, h - 2 * (int)ob));
	wlr_scene_node_set_position(&c->outer_border[3]->node, MAX(0, w - (int)ob), ob);
}

/* Same-size box of c->geom pushed just past the nearest monitor edge. */
static struct wlr_box
anim_slide_box(Client *c)
{
	struct wlr_box b = c->geom;
	struct wlr_box *w = &c->mon->w;
	int cx = b.x + b.width / 2, cy = b.y + b.height / 2;
	int dl = cx - w->x, dr = w->x + w->width - cx;
	int du = cy - w->y, dd = w->y + w->height - cy;

	if (MIN(dl, dr) < MIN(du, dd)) {
		if (dl < dr) b.x = w->x - b.width;
		else b.x = w->x + w->width;
	} else {
		if (du < dd) b.y = w->y - b.height;
		else b.y = w->y + w->height;
	}
	return b;
}

static struct wlr_box
anim_zoom_box(Client *c, float ratio)
{
	struct wlr_box b;

	b.width = (int)(c->geom.width * ratio);
	b.height = (int)(c->geom.height * ratio);
	b.x = c->geom.x + (c->geom.width - b.width) / 2;
	b.y = c->geom.y + (c->geom.height - b.height) / 2;
	return b;
}

/* Same-size box offscreen in the tag slide direction: dir > 0 means the
 * view moved forward (to a higher tag), so windows come from the far
 * edge. */
static struct wlr_box
anim_edge_box(Client *c, int dir)
{
	struct wlr_box b = c->geom;
	struct wlr_box *m = &c->mon->m;

	if (cfg.animations.tag_vertical)
		b.y = dir > 0 ? m->y + m->height : m->y - b.height;
	else
		b.x = dir > 0 ? m->x + m->width : m->x - b.width;
	return b;
}

/* Crop the surface to what fits inside the animated box so a smaller
 * intermediate box cannot leak final-size content past the borders. */
static void
anim_apply_clip(Client *c, const struct wlr_box *b)
{
	struct wlr_box clip;

	client_get_clip(c, &clip);
	clip.width = MAX(0, MIN(clip.width, (int)b->width - 2 * (int)c->bw));
	clip.height = MAX(0, MIN(clip.height, (int)b->height - 2 * (int)c->bw));
	wlr_scene_subsurface_tree_set_clip(&c->scene_surface->node, &clip);
}

static void
anim_finish(Client *c)
{
	if (c->anim_running) {
		c->anim_running = 0;
		c->anim_fade = 0;
		client_set_tree_opacity(c, 1.0f);
		client_border_alpha(c, 1.0f);
		c->anim_opacity = 1.0f;
	}
	c->anim_pending_open = 0;
	c->anim_tagin = 0;
	c->anim_retarget = 0;
}

static int
anim_box_dist(const struct wlr_box *a, const struct wlr_box *b)
{
	int dx = a->x - b->x, dy = a->y - b->y;
	int dw = a->width - b->width, dh = a->height - b->height;
	if (dx < 0) dx = -dx;
	if (dy < 0) dy = -dy;
	if (dw < 0) dw = -dw;
	if (dh < 0) dh = -dh;
	return dx + dy + dw + dh;
}

/* Start or retarget the geometry tween of c toward c->geom. */
static void
anim_target(Client *c)
{
	const CfgAnimations *a = &cfg.animations;
	struct wlr_box from;
	int dur, fade = 0, retarget = 0;
	float fade_from = 0.0f;

	if (c->anim_running && wlr_box_equal(&c->anim_to, &c->geom))
		return; /* same destination already in flight */

	if (c->anim_pending_open) {
		/* Keep the flag until the first rendered tick: a fresh window
		 * is resized twice on map (natural geometry, then its tile),
		 * and the slide start box must follow the FINAL box, so the
		 * window enters from its own edge instead of flying in from
		 * the corner its pre-tiling geometry sat at. */
		dur = a->duration_open;
		fade = a->fade_in || a->open_type == CFG_ANIM_FADE;
		switch (a->open_type) {
		case CFG_ANIM_SLIDE: from = anim_slide_box(c); break;
		case CFG_ANIM_ZOOM:  from = anim_zoom_box(c, 0.7f); break;
		default:             from = c->geom; break;
		}
	} else if (c->anim_tagin) {
		dur = a->duration_tag;
		from = anim_edge_box(c, c->anim_tagin);
		c->anim_tagin = 0;
	} else {
		from = c->anim_last;
		if (!from.width && !from.height)
			from = c->geom; /* never drawn yet */
		/* When this window shrinks to make room for a new one, match
		 * the open animation's duration and curve so the gap between
		 * the two windows stays stable instead of drifting. */
		if (c->geom.width < from.width || c->geom.height < from.height)
			dur = a->duration_open;
		else
			dur = a->duration_move;
	}

	if (dur <= 0 || (wlr_box_equal(&from, &c->geom) && !fade)) {
		anim_finish(c);
		client_draw_box(c, &c->geom);
		return;
	}

	if (c->anim_running && !c->anim_pending_open) {
		/* retarget mid flight: continue from the box on screen now.
		 * During the open cascade the from box was just recomputed
		 * from the final geometry above; the mid-flight box was never
		 * shown (no frame ran between the two resizes), so keeping it
		 * would fly the window in from its pre-tiling corner (B13).
		 * Shorten by the fraction of distance still left, so a
		 * retarget near the destination does not replay the full
		 * duration like a restart (which feels stuttery). */
		int old = anim_box_dist(&c->anim_from, &c->anim_to);
		int rem = anim_box_dist(&c->anim_last, &c->geom);
		if (old > 0 && rem < old) {
			float r = (float)rem / (float)old;
			if (r < 0.3f)
				r = 0.3f;
			dur = (int)(dur * r);
			if (dur < 30)
				dur = 30; /* avoid a pop for tiny hops */
		}
		from = c->anim_last;
		fade = fade || c->anim_fade;
		if (c->anim_fade)
			fade_from = c->anim_opacity;
		retarget = 1;
	}

	/* A move (non-fade) animation must never inherit a half-faded
	 * opacity left by an interrupted fade: reset to fully opaque so
	 * the window does not stay semi-transparent mid-transition. */
	if (!fade) {
		client_set_tree_opacity(c, 1.0f);
		client_border_alpha(c, 1.0f);
		c->anim_opacity = 1.0f;
	}
	c->anim_from = from;
	c->anim_to = c->geom;
	c->anim_dur = (uint32_t)dur;
	c->anim_t0 = now_ms();
	c->anim_fade = fade;
	c->anim_fade_from = fade_from;
	c->anim_retarget = retarget;
	c->anim_running = 1;
	client_draw_box(c, &from);
	anim_apply_clip(c, &from);
	if (fade) {
		/* Resume from the opacity on screen after a retarget,
		 * so a mid-fade window does not blink out and back in. */
		client_set_tree_opacity(c, fade_from);
		client_border_alpha(c, fade_from);
		c->anim_opacity = fade_from;
	}
	anim_kick(c->mon);
}

/* One tween step; returns 1 while the animation is still running. */
static int
anim_step(Client *c, uint32_t now)
{
	double p, e;
	struct wlr_box b, clip;

	/* the open has been shown on screen once: later resizes are moves */
	c->anim_pending_open = 0;

	if (!c->anim_dur || now - c->anim_t0 >= c->anim_dur)
		p = 1.0;
	else
		p = (double)(now - c->anim_t0) / c->anim_dur;
	e = c->anim_retarget ? anim_ease_retarget(p) : anim_ease(p);

	b.x = c->anim_from.x + (int)llround((c->anim_to.x - c->anim_from.x) * e);
	b.y = c->anim_from.y + (int)llround((c->anim_to.y - c->anim_from.y) * e);
	b.width = c->anim_from.width + (int)llround((c->anim_to.width - c->anim_from.width) * e);
	b.height = c->anim_from.height + (int)llround((c->anim_to.height - c->anim_from.height) * e);
	if (b.width < 1)
		b.width = 1;
	if (b.height < 1)
		b.height = 1;

	client_draw_box(c, &b);
	anim_apply_clip(c, &b);
	if (c->anim_fade) {
		/* eased alpha moves with the geometry instead of
		 * racing it linearly; opacity itself stays in range */
		float op = e < 0.0 ? 0.0f : e > 1.0 ? 1.0f : (float)e;

		op = c->anim_fade_from + (1.0f - c->anim_fade_from) * op;
		c->anim_opacity = op;
		client_set_tree_opacity(c, op);
		client_border_alpha(c, op);
	}

	if (p >= 1.0) {
		anim_finish(c);
		client_draw_box(c, &c->geom);
		client_get_clip(c, &clip);
		wlr_scene_subsurface_tree_set_clip(&c->scene_surface->node, &clip);
		return 0;
	}
	return 1;
}

/* Fadeout snapshots. The tree is a shallow copy of the client tree whose
 * scene buffers reference the same wlr_buffers, so no pixels are copied
 * and the snapshot survives the client. */
static void
snapshot_node(struct wlr_scene_node *node, struct wlr_scene_tree *dst, Fadeout *f)
{
	switch (node->type) {
	case WLR_SCENE_NODE_TREE: {
		struct wlr_scene_tree *t = wlr_scene_tree_from_node(node);
		struct wlr_scene_tree *copy = wlr_scene_tree_create(dst);
		struct wlr_scene_node *child;

		wlr_scene_node_set_position(&copy->node, node->x, node->y);
		f->ncopy++;
		/* Only zoom reads tree parts, so non-zoom snapshots skip
		 * recording them and leave the cap room for border rects. */
		if (f->zoom && f->nparts < (int)LENGTH(f->parts)) {
			FadePart *p = &f->parts[f->nparts++];
			p->node = &copy->node;
			p->x = node->x;
			p->y = node->y;
			p->w = p->h = 0;
		}
		wl_list_for_each(child, &t->children, link)
			if (child->enabled)
				snapshot_node(child, copy, f);
		break;
	}
	case WLR_SCENE_NODE_BUFFER: {
		struct wlr_scene_buffer *sb = wlr_scene_buffer_from_node(node);
		struct wlr_scene_buffer *copy = wlr_scene_buffer_create(dst, sb->buffer);

		wlr_scene_node_set_position(&copy->node, node->x, node->y);
		wlr_scene_buffer_set_opacity(copy, sb->opacity);
		wlr_scene_buffer_set_transform(copy, sb->transform);
		if (sb->dst_width || sb->dst_height)
			wlr_scene_buffer_set_dest_size(copy, sb->dst_width, sb->dst_height);
		if (!wlr_fbox_empty(&sb->src_box))
			wlr_scene_buffer_set_source_box(copy, &sb->src_box);
		f->ncopy++;
		if (f->zoom && f->nparts < (int)LENGTH(f->parts)) {
			FadePart *p = &f->parts[f->nparts++];
			p->node = &copy->node;
			p->x = node->x;
			p->y = node->y;
			p->w = sb->dst_width ? sb->dst_width :
					(sb->buffer ? sb->buffer->width : 0);
			p->h = sb->dst_height ? sb->dst_height :
					(sb->buffer ? sb->buffer->height : 0);
		}
		break;
	}
	case WLR_SCENE_NODE_RECT: {
		struct wlr_scene_rect *r = wlr_scene_rect_from_node(node);
		struct wlr_scene_rect *copy =
				wlr_scene_rect_create(dst, r->width, r->height, r->color);

		wlr_scene_node_set_position(&copy->node, node->x, node->y);
		f->ncopy++;
		if (f->nparts < (int)LENGTH(f->parts)) {
			FadePart *p = &f->parts[f->nparts++];
			p->node = &copy->node;
			p->x = node->x;
			p->y = node->y;
			p->w = r->width;
			p->h = r->height;
			memcpy(p->col, r->color, sizeof(p->col));
		}
		break;
	}
	}
}

static void
anim_fadeout_create(Client *c, struct wlr_box to, int dur, int fade, int zoom)
{
	Fadeout *f;
	struct wlr_scene_node *child;
	struct wlr_box from = c->anim_last;
	int surface_was_enabled;

	if (dur <= 0 || !c->scene || !c->scene->node.parent || !c->mon)
		return;
	if (!from.width && !from.height)
		from = c->geom;

	f = ecalloc(1, sizeof(*f));
	f->mon = c->mon;
	f->from = from;
	f->to = to;
	f->t0 = now_ms();
	f->dur = (uint32_t)dur;
	f->fade = fade;
	f->zoom = zoom;
	f->fade_from = (c->anim_running && c->anim_fade) ? c->anim_opacity : 1.0f;
	if (f->fade_from < 0.0f)
		f->fade_from = 0.0f;
	if (f->fade_from > 1.0f)
		f->fade_from = 1.0f;
	f->tree = wlr_scene_tree_create(c->scene->node.parent);

	/* the xdg scene tree may already be disabled by the unmap; the
	 * snapshot must see it enabled to copy the last frame */
	surface_was_enabled = c->scene_surface->node.enabled;
	wlr_scene_node_set_enabled(&c->scene_surface->node, 1);
	wl_list_for_each(child, &c->scene->children, link)
		if (child->enabled)
			snapshot_node(child, f->tree, f);
	wlr_scene_node_set_enabled(&c->scene_surface->node, surface_was_enabled);

	if (f->ncopy == 0) {
		wlr_scene_node_destroy(&f->tree->node);
		free(f);
		return;
	}
	wlr_scene_node_set_position(&f->tree->node, from.x, from.y);
	wl_list_insert(&fadeouts, &f->link);
	anim_kick(f->mon);
}

static void
anim_fadeout_close(Client *c)
{
	const CfgAnimations *a = &cfg.animations;
	struct wlr_box to;
	int fade, zoom = 0;

	if (!c->mon || a->close_type == CFG_ANIM_NONE || !c->scene->node.enabled)
		return; /* invisible windows close without a trace */

	fade = a->fade_out || a->close_type == CFG_ANIM_FADE;
	switch (a->close_type) {
	case CFG_ANIM_SLIDE: to = anim_slide_box(c); break;
	case CFG_ANIM_ZOOM:
		to = anim_zoom_box(c, 0.8f);
		zoom = 1;
		break;
	default: to = c->anim_last; break;
	}
	if (!to.width && !to.height)
		to = c->geom;
	anim_fadeout_create(c, to, a->duration_close, fade, zoom);
}

/* The old tag set slides out against the direction the view moved in. */
static void
anim_fadeout_tag(Client *c, int dir)
{
	struct wlr_box b = c->anim_last;
	struct wlr_box *m = &c->mon->m;

	if (!b.width && !b.height)
		b = c->geom;
	if (cfg.animations.tag_vertical)
		b.y = dir > 0 ? m->y - b.height : m->y + m->height;
	else
		b.x = dir > 0 ? m->x - b.width : m->x + m->width;
	anim_fadeout_create(c, b, cfg.animations.duration_tag, 0, 0);
}

static void
fadeout_set_look(Fadeout *f, const struct wlr_box *b, double p)
{
	float sx, sy, o;
	int i;

	wlr_scene_node_set_position(&f->tree->node, b->x, b->y);
	if (f->zoom && f->from.width && f->from.height) {
		/* uniform scale of the whole snapshot hierarchy */
		sx = (float)b->width / f->from.width;
		sy = (float)b->height / f->from.height;
		for (i = 0; i < f->nparts; i++) {
			FadePart *p = &f->parts[i];
			wlr_scene_node_set_position(p->node,
					(int)llround(p->x * sx), (int)llround(p->y * sy));
			if (p->node->type == WLR_SCENE_NODE_RECT)
				wlr_scene_rect_set_size(wlr_scene_rect_from_node(p->node),
						MAX(1, (int)llround(p->w * sx)),
						MAX(1, (int)llround(p->h * sy)));
			else if (p->w && p->h)
				wlr_scene_buffer_set_dest_size(wlr_scene_buffer_from_node(p->node),
						MAX(1, (int)llround(p->w * sx)),
						MAX(1, (int)llround(p->h * sy)));
		}
	}
	if (f->fade) {
		float rel = 1.0f - (float)p;

		if (rel < 0.0f)
			rel = 0.0f;
		if (rel > 1.0f)
			rel = 1.0f;
		/* Buffers restart from the captured opacity, rects stay
		 * relative because their stored alpha already includes it. */
		o = f->fade_from * rel;
		wlr_scene_node_for_each_buffer(&f->tree->node,
				scene_buffer_set_opacity_iter, &o);
		for (i = 0; i < f->nparts; i++) {
			FadePart *p = &f->parts[i];
			float col[4];

			if (p->node->type != WLR_SCENE_NODE_RECT)
				continue;
			memcpy(col, p->col, sizeof(col));
			col[3] *= rel;
			wlr_scene_rect_set_color(wlr_scene_rect_from_node(p->node), col);
		}
	}
}

static int
fadeouts_step(Monitor *m, uint32_t now)
{
	Fadeout *f, *tmp;
	int running = 0;

	wl_list_for_each_safe(f, tmp, &fadeouts, link) {
		double p, e;
		struct wlr_box b;

		if (f->mon != m)
			continue;
		if (!f->dur || now - f->t0 >= f->dur)
			p = 1.0;
		else
			p = (double)(now - f->t0) / f->dur;
		e = anim_ease(p);

		b.x = f->from.x + (int)llround((f->to.x - f->from.x) * e);
		b.y = f->from.y + (int)llround((f->to.y - f->from.y) * e);
		b.width = f->from.width + (int)llround((f->to.width - f->from.width) * e);
		b.height = f->from.height + (int)llround((f->to.height - f->from.height) * e);
		if (b.width < 1)
			b.width = 1;
		if (b.height < 1)
			b.height = 1;

		/* geometry eased with the same value, so slide and
		 * fade finish together */
		fadeout_set_look(f, &b, e);
		if (p >= 1.0) {
			wl_list_remove(&f->link);
			wlr_scene_node_destroy(&f->tree->node);
			free(f);
		} else
			running = 1;
	}
	return running;
}

static void
fadeouts_destroy_mon(Monitor *m)
{
	Fadeout *f, *tmp;

	wl_list_for_each_safe(f, tmp, &fadeouts, link) {
		if (f->mon != m)
			continue;
		wl_list_remove(&f->link);
		wlr_scene_node_destroy(&f->tree->node);
		free(f);
	}
}

static void
fadeouts_destroy_all(void)
{
	Fadeout *f, *tmp;

	wl_list_for_each_safe(f, tmp, &fadeouts, link) {
		wl_list_remove(&f->link);
		wlr_scene_node_destroy(&f->tree->node);
		free(f);
	}
}

static int
tags_low_idx(uint32_t tags)
{
	int i = 0;

	if (!tags)
		return 0;
	while (!(tags & 1u)) {
		tags >>= 1;
		i++;
	}
	return i;
}

/* Compare the old and new tag sets: leaving windows slide out as
 * snapshots, entering windows get the slide-in flag consumed by their
 * next resize. */
static void
anim_tag_switch(Monitor *m, uint32_t oldtags, uint32_t newtags)
{
	Client *c;
	int dir;


	if (!cfg.animations.enabled || cfg.animations.duration_tag <= 0)
		return;
	if (!oldtags || !newtags || oldtags == newtags)
		return;

	dir = tags_low_idx(newtags) >= tags_low_idx(oldtags) ? 1 : -1;

	wl_list_for_each(c, &clients, link) {
		if (c->mon != m || client_is_unmanaged(c))
			continue;
		if ((c->tags & oldtags) && !(c->tags & newtags)) {
			if (c->scene->node.enabled)
				anim_fadeout_tag(c, dir);
		} else if ((c->tags & newtags) && !(c->tags & oldtags)) {
			c->anim_tagin = dir;
		}
	}
}

/* Floating clients never pass through the tiling resize path on a tag
 * switch; run their pending slide-in here. */
static void
anim_tag_finish_pending(Monitor *m)
{
	Client *c;

	if (!cfg.animations.enabled)
		return;
	wl_list_for_each(c, &clients, link) {
		if (c->mon != m || !c->anim_tagin)
			continue;
		if (VISIBLEON(c, m))
			resize(c, c->geom, 0);
		else
			c->anim_tagin = 0;
	}
}

void
resize(Client *c, struct wlr_box geo, int interact)
{
	struct wlr_box *bbox;
	struct wlr_box clip;

	if (!c->mon || !client_surface(c)->mapped)
		return;

	bbox = interact ? &sgeom : &c->mon->w;

	client_set_bounds(c, geo.width, geo.height);
	/* Keep track of whether the requested geometry actually changed, so an
	 * in-flight tag slide-in is not cancelled by a redundant resize (e.g.
	 * a floating client committing its surface mid-animation). */
	int same_geom = wlr_box_equal(&c->geom, &geo);

	c->geom = geo;
	applybounds(c, bbox);

	/* The client is configured at its final size right away; the tween
	 * only moves the scene tree. Grabs follow the cursor instantly. */
	if (c->anim_running && same_geom && cfg.animations.enabled) {
		/* keep the in-flight animation running */
	} else if (interact || c == grabc || !cfg.animations.enabled) {
		anim_finish(c);
		client_draw_box(c, &c->geom);
	} else {
		anim_target(c);
	}

	/* this is a no-op if size hasn't changed */
	c->resize = client_set_size(c, c->geom.width - 2 * c->bw,
			c->geom.height - 2 * c->bw);
	if (!c->anim_running) {
		client_get_clip(c, &clip);
		wlr_scene_subsurface_tree_set_clip(&c->scene_surface->node, &clip);
	}
}

void
run(char *startup_cmd)
{
	/* Add a Unix socket to the Wayland display. */
	const char *socket = wl_display_add_socket_auto(dpy);
	if (!socket)
		die("startup: display_add_socket_auto");
	setenv("WAYLAND_DISPLAY", socket, 1);

	/* Start the backend. This will enumerate outputs and inputs, become the DRM
	 * master, etc */
	if (!wlr_backend_start(backend))
		die("startup: backend_start (check seat access, DRM device, video group)");

	/* Now that the socket exists and the backend is started, run the startup command */
	if (startup_cmd) {
		int piperw[2];
		if (pipe(piperw) < 0)
			die("startup: pipe:");
		if ((child_pid = fork()) < 0)
			die("startup: fork:");
		if (child_pid == 0) {
			setsid();
			dup2(piperw[0], STDIN_FILENO);
			close(piperw[0]);
			close(piperw[1]);
			execl("/bin/sh", "/bin/sh", "-c", startup_cmd, NULL);
			die("startup: execl:");
		}
		dup2(piperw[1], STDOUT_FILENO);
		close(piperw[1]);
		close(piperw[0]);
	}

	/* Mark stdout as non-blocking as to avoid the startup script
	 * causing vindle to freeze when a user neither closes stdin
	 * nor consumes standard input in their startup script */

	if (fd_set_nonblock(STDOUT_FILENO) < 0)
		close(STDOUT_FILENO);

	printstatus();

	/* Launch autostart commands now that the socket is live and the backend
	 * is running. Commands run sequentially in a detached child process so
	 * the compositor never blocks. */
	config_autostart_run(&cfg);

	/* At this point the outputs are initialized, choose initial selmon based on
	 * cursor position, and set default cursor image */
	{
		Monitor *at_cursor = xytomon(cursor->x, cursor->y);

		if (at_cursor)
			selmon = at_cursor;
	}

	wlr_cursor_warp_closest(cursor, NULL, cursor->x, cursor->y);
	wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

	/* Run the Wayland event loop. This does not return until you exit the
	 * compositor. Starting the backend rigged up all of the necessary event
	 * loop configuration to listen to libinput events, DRM events, generate
	 * frame events at the refresh rate, and so on. */
	wl_display_run(dpy);
}

void
setcursor(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client provides a cursor image */
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	/* If we're "grabbing" the cursor, don't use the client's image, we will
	 * restore it after "grabbing" sending a leave event, followed by a enter
	 * event, which will result in the client requesting set the cursor surface */
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	/* This can be sent by any client, so we check to make sure this one
	 * actually has pointer focus first. If so, we can tell the cursor to
	 * use the provided surface as the cursor image. It will set the
	 * hardware cursor on the output that it's currently on and continue to
	 * do so as the cursor moves between outputs. */
	if (event->seat_client == seat->pointer_state.focused_client)
		wlr_cursor_set_surface(cursor, event->surface,
				event->hotspot_x, event->hotspot_y);
}

void
setcursorshape(struct wl_listener *listener, void *data)
{
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	/* This can be sent by any client, so we check to make sure this one
	 * actually has pointer focus first. If so, we can tell the cursor to
	 * use the provided cursor shape. */
	if (event->seat_client == seat->pointer_state.focused_client)
		wlr_cursor_set_xcursor(cursor, cursor_mgr,
				wlr_cursor_shape_v1_name(event->shape));
}

void
setfloating(Client *c, int floating)
{
	Client *p = client_get_parent(c);
	c->isfloating = floating;
	/* If in floating layout do not change the client's layer */
	if (!c->mon || !client_surface(c)->mapped || !c->mon->lt[c->mon->sellt]->arrange)
		return;
	wlr_scene_node_reparent(&c->scene->node, layers[c->isfullscreen ||
			(p && p->isfullscreen) ? LyrFS
			: c->isfloating ? LyrFloat : LyrTile]);
	arrange(c->mon);
	printstatus();
}

void
setfullscreen(Client *c, int fullscreen)
{
	c->isfullscreen = fullscreen;
	if (!c->mon || !client_surface(c)->mapped)
		return;
	c->ibw = fullscreen ? 0 : cfg.appearance.inner_border_px;
	c->obw = fullscreen ? 0 : cfg.appearance.outer_border_px;
	c->bw  = c->ibw + c->obw;
	client_set_fullscreen(c, fullscreen);
	wlr_scene_node_reparent(&c->scene->node, layers[c->isfullscreen
			? LyrFS : c->isfloating ? LyrFloat : LyrTile]);

	if (fullscreen) {
		c->prev = c->geom;
		resize(c, c->mon->m, 0);
	} else {
		/* restore previous size instead of arrange for floating windows since
		 * client positions are set by the user and cannot be recalculated */
		resize(c, c->prev, 0);
	}
	arrange(c->mon);
	printstatus();
}

void
setlayout(const Arg *arg)
{
	if (!selmon)
		return;
	/* arg->ui is an index into layouts[]. If out of range, just toggle. */
	if (arg && arg->ui < LENGTH(layouts)) {
		if (selmon->lt[selmon->sellt] != &layouts[arg->ui])
			selmon->sellt ^= 1;
		selmon->lt[selmon->sellt] = &layouts[arg->ui];
	} else {
		selmon->sellt ^= 1;
	}
	strncpy(selmon->ltsymbol, selmon->lt[selmon->sellt]->symbol, LENGTH(selmon->ltsymbol));
	arrange(selmon);
	printstatus();
}

void
setmon(Client *c, Monitor *m, uint32_t newtags)
{
	Monitor *oldmon = c->mon;

	if (oldmon == m)
		return;
	c->mon = m;
	c->prev = c->geom;

	/* Scene graph sends surface leave/enter events on move and resize */
	if (oldmon)
		arrange(oldmon);
	if (m) {
		/* Make sure window actually overlaps with the monitor */
		resize(c, c->geom, 0);
		c->tags = newtags ? newtags : m->tagset[m->seltags]; /* assign tags of target monitor */
		setfullscreen(c, c->isfullscreen); /* This will call arrange(c->mon) */
		setfloating(c, c->isfloating);
	}
	focusclient(focustop(selmon), 1);
}

void
setpsel(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in dwl we always honor them
	 */
	struct wlr_seat_request_set_primary_selection_event *event = data;
	wlr_seat_set_primary_selection(seat, event->source, event->serial);
}

void
setsel(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in dwl we always honor them
	 */
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(seat, event->source, event->serial);
}

/* Config hot reload callback is fired by the inotify watcher */

static void
on_config_reload(const Config *newcfg, void *ud)
{
	Monitor *m;
	Client *c;
	float old_curve[4];
	int curve_changed;
	(void)ud;
	memcpy(old_curve, cfg.animations.curve, sizeof(old_curve));
	cfg = *newcfg;
	anim_curve_init();
	/* In-flight tweens keep their stored timing, so a new curve
	 * would teleport them: finish them like the disabled case. */
	curve_changed = memcmp(old_curve, cfg.animations.curve,
	                       sizeof(old_curve)) != 0;
	if (!cfg.animations.enabled || curve_changed) {
		/* finish anything in flight so nothing stays half faded */
		wl_list_for_each(c, &clients, link) {
			int was_running = c->anim_running;

			/* Pending flags clear even when nothing is in flight. */
			anim_finish(c);
			if (!was_running)
				continue;
			client_draw_box(c, &c->geom);
			struct wlr_box clip;
			client_get_clip(c, &clip);
			wlr_scene_subsurface_tree_set_clip(&c->scene_surface->node, &clip);
		}
		fadeouts_destroy_all();
	}
	wl_list_for_each(m, &mons, link) {
		/* Re-apply monitor rule fields that arrange reads live.
		 * Same match as createmon: first rule with empty name or
		 * substring of the output name. Gaps stay runtime state
		 * (Mod+g toggles them; reload must not clobber the toggle). */
		for (int ri = 0; ri < cfg.nmonitors; ri++) {
			const CfgMonitorRule *r = &cfg.monitors[ri];
			if (!r->name[0] || strstr(m->wlr_output->name, r->name)) {
				m->mfact = r->mfact;
				m->nmaster = r->nmaster;
				break;
			}
		}
		arrange(m);
	}
	printstatus();
}

/* Config search order: explicit path, user file, installed default.
 * The returned pointer stays valid only while both buffers live. */
static const char *
resolve_cfg_path(char *userbuf, size_t userlen, char *etcbuf, size_t etclen)
{
	struct stat st;

	if (custom_cfg_path)
		return custom_cfg_path;
	config_get_path(userbuf, userlen);
	if (stat(userbuf, &st) == 0)
		return userbuf;
	snprintf(etcbuf, etclen, "%s/config.lua", VINDLE_ETCDIR);
	return etcbuf;
}

void
setup(void)
{
	int drm_fd, i, sig[] = {SIGCHLD, SIGPIPE};
	struct sigaction sa = {.sa_flags = SA_RESTART, .sa_handler = handlesig};
	sigemptyset(&sa.sa_mask);

	for (i = 0; i < (int)LENGTH(sig); i++)
		sigaction(sig[i], &sa, NULL);

	/* Load config before anything else so all settings are ready */
	{
		char cfgpath[1024];
		char etcpath[1024];
		const char *path = resolve_cfg_path(cfgpath, sizeof(cfgpath),
		                                    etcpath, sizeof(etcpath));
		int debug_override = (cfg.log_level == WLR_DEBUG); /* set by -d flag in main() */
		if (config_load(path, &cfg) < 0) {
			if (!custom_cfg_path)
				fprintf(stderr, "vindle: copy '%s' to '%s' and edit the copy\n",
				        path, cfgpath);
			die("failed to load config from '%s'", path);
		}
		if (debug_override)
			cfg.log_level = WLR_DEBUG;
	}

	wlr_log_init(cfg.log_level, NULL);

	wl_list_init(&fadeouts);
	anim_curve_init();

	/* The Wayland display is managed by libwayland. It handles accepting
	 * clients from the Unix socket, managing Wayland globals, and so on and so forth */
	dpy = wl_display_create();
	event_loop = wl_display_get_event_loop(dpy);
	wl_event_loop_add_signal(event_loop, SIGINT, handlesig_term, NULL);
	wl_event_loop_add_signal(event_loop, SIGTERM, handlesig_term, NULL);
	ipc_init();
	workspaces_init();

	/* Start the inotify config watcher */

	{
		char cfgpath[1024];
		char etcpath[1024];
		const char *path = resolve_cfg_path(cfgpath, sizeof(cfgpath),
		                                    etcpath, sizeof(etcpath));
		cfg_watch_src = config_watch_start(event_loop, path,
		                                    on_config_reload, NULL);
	}

	/* The backend is a wlroots feature which abstracts the underlying input and
	 * output hardware. The autocreate option will choose the most suitable
	 * backend based on the current environment, such as opening an X11 window
	 * if an X11 server is running. */
	if (!(backend = wlr_backend_autocreate(event_loop, &session)))
		die("couldn't create backend");

	/* Initialize the scene graph used to lay out windows */
	scene = wlr_scene_create();
	root_bg = wlr_scene_rect_create(&scene->tree, 0, 0, cfg.appearance.root_color);
	for (i = 0; i < NUM_LAYERS; i++)
		layers[i] = wlr_scene_tree_create(&scene->tree);
	drag_icon = wlr_scene_tree_create(&scene->tree);
	wlr_scene_node_place_below(&drag_icon->node, &layers[LyrBlock]->node);

	/* Autocreates a renderer, either Pixman, GLES2 or Vulkan for us. The user
	 * can also specify a renderer using the WLR_RENDERER env var.
	 * The renderer is responsible for defining the various pixel formats it
	 * supports for shared memory, this configures that for clients. */
	if (!(drw = wlr_renderer_autocreate(backend)))
		die("couldn't create renderer");
	wl_signal_add(&drw->events.lost, &gpu_reset);

	/* Create shm, drm and linux_dmabuf interfaces by ourselves.
	 * The simplest way is to call:
	 *      wlr_renderer_init_wl_display(drw);
	 * but we need to create the linux_dmabuf interface manually to integrate it
	 * with wlr_scene. */
	wlr_renderer_init_wl_shm(drw, dpy);

	if (wlr_renderer_get_texture_formats(drw, WLR_BUFFER_CAP_DMABUF)) {
		wlr_drm_create(dpy, drw);
		wlr_scene_set_linux_dmabuf_v1(scene,
				wlr_linux_dmabuf_v1_create_with_renderer(dpy, 5, drw));
	}

	if ((drm_fd = wlr_renderer_get_drm_fd(drw)) >= 0 && drw->features.timeline
			&& backend->features.timeline)
		wlr_linux_drm_syncobj_manager_v1_create(dpy, 1, drm_fd);

	/* Autocreates an allocator for us.
	 * The allocator is the bridge between the renderer and the backend. It
	 * handles the buffer creation, allowing wlroots to render onto the
	 * screen */
	if (!(alloc = wlr_allocator_autocreate(backend, drw)))
		die("couldn't create allocator");

	/* This creates some hands-off wlroots interfaces. The compositor is
	 * necessary for clients to allocate surfaces and the data device manager
	 * handles the clipboard. Each of these wlroots interfaces has room for you
	 * to dig your fingers in and play with their behavior if you want. Note that
	 * the clients cannot set the selection directly without compositor approval,
	 * see the setsel() function. */
	compositor = wlr_compositor_create(dpy, 6, drw);
	wlr_subcompositor_create(dpy);
	wlr_data_device_manager_create(dpy);
	wlr_export_dmabuf_manager_v1_create(dpy);
	wlr_screencopy_manager_v1_create(dpy);
	wlr_data_control_manager_v1_create(dpy);
	wlr_ext_data_control_manager_v1_create(dpy, 1);
	wlr_primary_selection_v1_device_manager_create(dpy);
	wlr_viewporter_create(dpy);
	wlr_single_pixel_buffer_manager_v1_create(dpy);
	wlr_fractional_scale_manager_v1_create(dpy, 1);
	wlr_presentation_create(dpy, backend, 2);
	wlr_alpha_modifier_v1_create(dpy);

	/* Initializes the interface used to implement urgency hints */
	activation = wlr_xdg_activation_v1_create(dpy);
	wl_signal_add(&activation->events.request_activate, &request_activate);

	wlr_scene_set_gamma_control_manager_v1(scene, wlr_gamma_control_manager_v1_create(dpy));

	power_mgr = wlr_output_power_manager_v1_create(dpy);
	wl_signal_add(&power_mgr->events.set_mode, &output_power_mgr_set_mode);

	/* Creates an output layout, which is a wlroots utility for working with an
	 * arrangement of screens in a physical layout. */
	output_layout = wlr_output_layout_create(dpy);
	wl_signal_add(&output_layout->events.change, &layout_change);

    wlr_xdg_output_manager_v1_create(dpy, output_layout);

	/* Configure a listener to be notified when new outputs are available on the
	 * backend. */
	wl_list_init(&mons);
	wl_signal_add(&backend->events.new_output, &new_output);

	/* Set up our client lists, the xdg-shell and the layer-shell. The xdg-shell is a
	 * Wayland protocol which is used for application windows. For more
	 * detail on shells, refer to the article:
	 *
	 * https://drewdevault.com/2018/07/29/Wayland-shells.html
	 */
	wl_list_init(&clients);
	wl_list_init(&fstack);

	xdg_shell = wlr_xdg_shell_create(dpy, 6);
	wl_signal_add(&xdg_shell->events.new_toplevel, &new_xdg_toplevel);
	wl_signal_add(&xdg_shell->events.new_popup, &new_xdg_popup);

	layer_shell = wlr_layer_shell_v1_create(dpy, 3);
	wl_signal_add(&layer_shell->events.new_surface, &new_layer_surface);

	idle_notifier = wlr_idle_notifier_v1_create(dpy);

	idle_inhibit_mgr = wlr_idle_inhibit_v1_create(dpy);
	wl_signal_add(&idle_inhibit_mgr->events.new_inhibitor, &new_idle_inhibitor);

	session_lock_mgr = wlr_session_lock_manager_v1_create(dpy);
	wl_signal_add(&session_lock_mgr->events.new_lock, &new_session_lock);
	locked_bg = wlr_scene_rect_create(layers[LyrBlock], sgeom.width, sgeom.height,
			(float [4]){0.1f, 0.1f, 0.1f, 1.0f});
	wlr_scene_node_set_enabled(&locked_bg->node, 0);

	/* Use decoration protocols to negotiate server-side decorations */
	wlr_server_decoration_manager_set_default_mode(
			wlr_server_decoration_manager_create(dpy),
			WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
	xdg_decoration_mgr = wlr_xdg_decoration_manager_v1_create(dpy);
	wl_signal_add(&xdg_decoration_mgr->events.new_toplevel_decoration, &new_xdg_decoration);

	pointer_constraints = wlr_pointer_constraints_v1_create(dpy);
	wl_signal_add(&pointer_constraints->events.new_constraint, &new_pointer_constraint);

	relative_pointer_mgr = wlr_relative_pointer_manager_v1_create(dpy);

	/*
	 * Creates a cursor, which is a wlroots utility for tracking the cursor
	 * image shown on screen.
	 */
	cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(cursor, output_layout);

	/* Creates an xcursor manager, another wlroots utility which loads up
	 * Xcursor themes to source cursor images from and makes sure that cursor
	 * images are available at all scale factors on the screen (necessary for
	 * HiDPI support). Scaled cursors will be loaded with each output. */
	cursor_mgr = wlr_xcursor_manager_create(NULL, 24);
	setenv("XCURSOR_SIZE", "24", 1);

	/*
	 * wlr_cursor *only* displays an image on screen. It does not move around
	 * when the pointer moves. However, we can attach input devices to it, and
	 * it will generate aggregate events for all of them. In these events, we
	 * can choose how we want to process them, forwarding them to clients and
	 * moving the cursor around. More detail on this process is described in
	 * https://drewdevault.com/2018/07/17/Input-handling-in-wlroots.html
	 *
	 * And more comments are sprinkled throughout the notify functions above.
	 */
	wl_signal_add(&cursor->events.motion, &cursor_motion);
	wl_signal_add(&cursor->events.motion_absolute, &cursor_motion_absolute);
	wl_signal_add(&cursor->events.button, &cursor_button);
	wl_signal_add(&cursor->events.axis, &cursor_axis);
	wl_signal_add(&cursor->events.frame, &cursor_frame);

	cursor_shape_mgr = wlr_cursor_shape_manager_v1_create(dpy, 1);
	wl_signal_add(&cursor_shape_mgr->events.request_set_shape, &request_set_cursor_shape);

	/*
	 * Configures a seat, which is a single "seat" at which a user sits and
	 * operates the computer. This conceptually includes up to one keyboard,
	 * pointer, touch, and drawing tablet device. We also rig up a listener to
	 * let us know when new input devices are available on the backend.
	 */
	wl_signal_add(&backend->events.new_input, &new_input_device);
	virtual_keyboard_mgr = wlr_virtual_keyboard_manager_v1_create(dpy);
	wl_signal_add(&virtual_keyboard_mgr->events.new_virtual_keyboard,
			&new_virtual_keyboard);
	virtual_pointer_mgr = wlr_virtual_pointer_manager_v1_create(dpy);
    wl_signal_add(&virtual_pointer_mgr->events.new_virtual_pointer,
            &new_virtual_pointer);

	seat = wlr_seat_create(dpy, "seat0");
	wl_signal_add(&seat->events.request_set_cursor, &request_cursor);
	wl_signal_add(&seat->events.request_set_selection, &request_set_sel);
	wl_signal_add(&seat->events.request_set_primary_selection, &request_set_psel);
	wl_signal_add(&seat->events.request_start_drag, &request_start_drag);
	wl_signal_add(&seat->events.start_drag, &start_drag);

	kb_group = createkeyboardgroup();
	wl_list_init(&kb_group->destroy.link);

	output_mgr = wlr_output_manager_v1_create(dpy);
	wl_signal_add(&output_mgr->events.apply, &output_mgr_apply);
	wl_signal_add(&output_mgr->events.test, &output_mgr_test);

	/* Make sure XWayland clients don't connect to the parent X server,
	 * e.g when running in the x11 backend or the wayland backend and the
	 * compositor has Xwayland support */
	unsetenv("DISPLAY");
#ifdef XWAYLAND
	/*
	 * Initialise the XWayland X server.
	 * It will be started when the first X client is started.
	 */
	if ((xwayland = wlr_xwayland_create(dpy, compositor, 1))) {
		wl_signal_add(&xwayland->events.ready, &xwayland_ready);
		wl_signal_add(&xwayland->events.new_surface, &new_xwayland_surface);

		setenv("DISPLAY", xwayland->display_name, 1);
	} else {
		fprintf(stderr, "failed to setup XWayland X server, continuing without it\n");
	}
#endif
}

void
spawn(const Arg *arg)
{
	pid_t pid;

	if (!arg->v || !((char **)arg->v)[0]) {
		fprintf(stderr, "vindle: spawn with no command\n");
		return;
	}
	pid = fork();
	if (pid == 0) {
		int fd, maxfd;
		setsid();
		/* Drop inherited signal handlers and stray descriptors. */
		for (fd = 1; fd < 64; fd++)
			signal(fd, SIG_DFL);
		maxfd = (int)sysconf(_SC_OPEN_MAX);
		if (maxfd < 0)
			maxfd = 1024;
		for (fd = 3; fd < maxfd; fd++)
			close(fd);
		dup2(STDERR_FILENO, STDOUT_FILENO);
		execvp(((char **)arg->v)[0], (char **)arg->v);
		die("vindle: execvp %s failed:", ((char **)arg->v)[0]);
	}
	if (pid < 0)
		perror("vindle: fork");
}

void
startdrag(struct wl_listener *listener, void *data)
{
	struct wlr_drag *drag = data;
	if (!drag->icon)
		return;

	drag->icon->data = &wlr_scene_drag_icon_create(drag_icon, drag->icon)->node;
	LISTEN_STATIC(&drag->icon->events.destroy, destroydragicon);
}

/* tag/view keys apply to the dragged window mid-drag. */
static Client *
dragtarget(void)
{
	if (grabc && (cursor_mode == CurMove || cursor_mode == CurResize))
		return grabc;
	return NULL;
}

void
tag(const Arg *arg)
{
	Client *sel;
	if (!selmon)
		return;
	sel = dragtarget();
	if (!sel)
		sel = focustop(selmon);
	if (!sel || (arg->ui & TAGMASK) == 0)
		return;

	/* Remove from the source tag's dwindle tree */
	dwindle_remove_client(sel);
	sel->tags = arg->ui & TAGMASK;
	focusclient(focustop(selmon), 1);
	arrange(selmon);
	printstatus();
}

void
tagmon(const Arg *arg)
{
	Client *sel = dragtarget();

	if (!sel)
		sel = focustop(selmon);
	if (sel)
		setmon(sel, dirtomon(arg->i), 0);
}


/* dwindle helpers */

/*
 * Returns the 0-based index of the lowest set tag bit for monitor m.
 * For single-tag views this is the exact tag. For multi-tag views it 
 * picks the lowest bit */

static inline int
current_tag_idx(Monitor *m)
{
	uint32_t tags = m->tagset[m->seltags] & TAGMASK;
	if (!tags)
		return 0;
	int idx = 0;
	while (!(tags & 1u)) { tags >>= 1; idx++; }
	return idx < TAGCOUNT ? idx : 0;
}

/* Split ratio from the monitor mfact, clamped like dwm.
 * mfact 0.5 yields 1.0, i.e. byte-identical geometry to before H1. */
static float
dwindle_ratio(Monitor *m)
{
	float r = m->mfact * 2.0f;
	if (r < 0.1f)
		r = 0.1f;
	if (r > 1.9f)
		r = 1.9f;
	return r;
}

static DwindleNode *
dwindle_new_node(void)
{
	DwindleNode *n = ecalloc(1, sizeof(*n));
	return n;
}

void
dwindle_free_tree(DwindleNode *n)
{
	if (!n)
		return;
	dwindle_free_tree(n->children[0]);
	dwindle_free_tree(n->children[1]);
	free(n);
}

static DwindleNode *
dwindle_find_leaf(DwindleNode *n, Client *c)
{
	if (!n)
		return NULL;
	if (!n->is_node)
		return n->client == c ? n : NULL;
	DwindleNode *r = dwindle_find_leaf(n->children[0], c);
	return r ? r : dwindle_find_leaf(n->children[1], c);
}

static DwindleNode *
dwindle_first_leaf(DwindleNode *n)
{
	if (!n)
		return NULL;
	while (n->is_node)
		n = n->children[0];
	return n;
}

static DwindleNode *
dwindle_first_tiled_leaf(DwindleNode *n)
{
	DwindleNode *r;

	if (!n)
		return NULL;
	if (!n->is_node)
		return (n->client && !n->client->isfloating &&
		        !n->client->isfullscreen) ? n : NULL;
	r = dwindle_first_tiled_leaf(n->children[0]);
	return r ? r : dwindle_first_tiled_leaf(n->children[1]);
}

/*
 * Recursively distribute geometry downward from node n
 * gap is inner gap pixels between the two halves
 * ratio is the first-child share doubled: 1.0 splits evenly,
 * 2*mfact honors the monitor mfact (0.5 keeps old geometry)
 */

static void
dwindle_recalc(DwindleNode *n, int gap, float ratio)
{
	if (!n)
		return;

	if (!n->is_node) {
		if (n->client && !n->client->isfullscreen)
			resize(n->client, n->box, 0);
		return;
	}

	/* Wider than tall -> split left/right; taller -> split top/bottom. */
	n->split_top = (n->box.height > n->box.width);

	if (!n->split_top) {
		int w1 = MAX(1, (int)(n->box.width / 2.0f * ratio) - gap / 2);
		n->children[0]->box = (struct wlr_box){
			n->box.x, n->box.y, w1, n->box.height
		};
		n->children[1]->box = (struct wlr_box){
			n->box.x + w1 + gap, n->box.y,
			MAX(1, n->box.width - w1 - gap), n->box.height
		};
	} else {
		int h1 = MAX(1, (int)(n->box.height / 2.0f * ratio) - gap / 2);
		n->children[0]->box = (struct wlr_box){
			n->box.x, n->box.y, n->box.width, h1
		};
		n->children[1]->box = (struct wlr_box){
			n->box.x, n->box.y + h1 + gap,
			n->box.width, MAX(1, n->box.height - h1 - gap)
		};
	}

	dwindle_recalc(n->children[0], gap, ratio);
	dwindle_recalc(n->children[1], gap, ratio);
}

/*
 * Insert new_c into the tree, bisecting the focused client's node
 * It falls back to the first leaf if focused is NULL or not in the tree
 */

static void
dwindle_insert(DwindleNode **root, Client *new_c, Client *focused, DwindleHint *hint)
{
	DwindleNode *new_leaf  = dwindle_new_node();
	new_leaf->client  = new_c;
	new_leaf->is_node = 0;

	if (!*root) {
		*root = new_leaf;
		return;
	}

	DwindleNode *opening_on = focused
		? dwindle_find_leaf(*root, focused) : NULL;
	if (!opening_on)
		opening_on = dwindle_first_tiled_leaf(*root);
	if (!opening_on)
		opening_on = dwindle_first_leaf(*root);

	if (hint) {
		int split_top = (opening_on->box.height > opening_on->box.width);
		hint->old_box = opening_on->box;
		hint->edge = split_top ? EDGE_BOTTOM : EDGE_RIGHT;
	}

	DwindleNode *new_parent   = dwindle_new_node();
	new_parent->is_node       = 1;
	new_parent->box           = opening_on->box;
	new_parent->parent        = opening_on->parent;
	new_parent->split_top     = (opening_on->box.height > opening_on->box.width);
	new_parent->children[0]   = opening_on;
	new_parent->children[1]   = new_leaf;

	opening_on->parent = new_parent;
	new_leaf->parent   = new_parent;

	if (new_parent->parent) {
		if (new_parent->parent->children[0] == opening_on)
			new_parent->parent->children[0] = new_parent;
		else
			new_parent->parent->children[1] = new_parent;
	} else {
		*root = new_parent;
	}
}

/*
 * Remove client c from the tree, promoting its sibling upward.
 */

static void
dwindle_remove(DwindleNode **root, Client *c, DwindleHint *hint)
{
	DwindleNode *leaf = dwindle_find_leaf(*root, c);
	if (!leaf)
		return;

	DwindleNode *parent = leaf->parent;
	if (!parent) {
		free(leaf);
		*root = NULL;
		return;
	}

	int leaf_is_first = (parent->children[0] == leaf);
	DwindleNode *sibling    = leaf_is_first
		? parent->children[1] : parent->children[0];
	DwindleNode *grandparent = parent->parent;

	if (hint) {
		hint->old_box = sibling->box;
		hint->edge = parent->split_top
			? (leaf_is_first ? EDGE_TOP    : EDGE_BOTTOM)
			: (leaf_is_first ? EDGE_LEFT   : EDGE_RIGHT);
	}

	sibling->parent = grandparent;
	if (grandparent) {
		if (grandparent->children[0] == parent)
			grandparent->children[0] = sibling;
		else
			grandparent->children[1] = sibling;
	} else {
		*root = sibling;
	}

	free(leaf);
	free(parent);
}

/* Remove c from every monitor's per-tag tree and call from unmapnotify(). */

static void
dwindle_remove_client(Client *c)
{
	Monitor *m;
	wl_list_for_each(m, &mons, link)
		for (int i = 0; i < TAGCOUNT; i++) {
			/* A freed anchor must never compare equal later. */
			if (m->dwindle_focus[i] == c)
				m->dwindle_focus[i] = NULL;
			dwindle_remove(&m->dwindle_root[i], c, NULL);
		}
}

/* layout entry point */

void
dwindle(Monitor *m)
{
	Client *c;
	int n = 0, e;

	wl_list_for_each(c, &clients, link)
		if (VISIBLEON(c, m) && !c->isfloating && !c->isfullscreen)
			n++;

	if (n == 0)
		return;

	e = (m->gaps && !(cfg.appearance.smart_gaps && n == 1)) ? (int)cfg.appearance.gaps : 0;

	int ti = current_tag_idx(m);
	DwindleNode **root = &m->dwindle_root[ti];

	/* prune leaves whose clients are no longer tiled here */
	if (*root) {
		/* Tree nodes are bounded by twice the client count. */
		int cap = 2 * (int)wl_list_length(&clients) + 2;
		DwindleNode **stack = ecalloc((size_t)cap, sizeof(*stack));
		Client      **stale = ecalloc((size_t)cap, sizeof(*stale));
		int sp = 0, sc = 0;

		stack[sp++] = *root;

		while (sp > 0) {
			DwindleNode *nd = stack[--sp];
			if (!nd->is_node) {
				Client *lc = nd->client;

				if (!lc || !VISIBLEON(lc, m) || lc->isfloating)
					stale[sc++] = lc;
			} else {
				if (nd->children[1]) stack[sp++] = nd->children[1];
				if (nd->children[0]) stack[sp++] = nd->children[0];
			}
		}

		for (int i = 0; i < sc; i++)
			dwindle_remove(root, stale[i], NULL);
		free(stack);
		free(stale);
	}

	/* insert any newly visible client, splitting the focused node.
	 * Use m->dwindle_focus[ti] so it actually splits what the user
	 * was looking at when they spawned the window, rather than whatever
	 * focustop() happens to return */

	Client *focused = m->dwindle_focus[ti];

	if (focused && (focused->isfullscreen || focused->isfloating ||
	                !VISIBLEON(focused, m)))
		focused = NULL;

	wl_list_for_each(c, &clients, link) {
		if (!VISIBLEON(c, m) || c->isfloating || c->isfullscreen)
			continue;
		if (!dwindle_find_leaf(*root, c)) {
			dwindle_insert(root, c, focused, NULL);
			focused = c;
		}
	}

	/* assign root box and recurse */
	if (*root) {
		(*root)->box = (struct wlr_box){
			m->w.x + e,
			m->w.y + e,
			MAX(1, m->w.width  - 2 * e),
			MAX(1, m->w.height - 2 * e),
		};
		dwindle_recalc(*root, e, dwindle_ratio(m));
	}
}

void
togglefloating(const Arg *arg)
{
	Client *sel = focustop(selmon);
	/* return if fullscreen */
	if (sel && !sel->isfullscreen)
		setfloating(sel, !sel->isfloating);
}

void
togglefullscreen(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		setfullscreen(sel, !sel->isfullscreen);
}

void
togglegaps(const Arg *arg)
{
	if (!selmon)
		return;
	selmon->gaps = !selmon->gaps;
	arrange(selmon);
}

/* swapdir is essentially focusdir but swap */

void
swapdir(const Arg *arg)
{
	Client *c, *other = NULL;
	Client *sel = focustop(selmon);
	int sx, sy, cx, cy;
	double bestdist = 1e18, dist;

	if (!sel || sel->isfloating || sel->isfullscreen)
		return;

	client_center(sel, &sx, &sy);

	wl_list_for_each(c, &clients, link) {
		if (c == sel || !VISIBLEON(c, selmon) || c->isfloating || c->isfullscreen)
			continue;

		client_center(c, &cx, &cy);

		switch (arg->i) {
		case WLR_DIRECTION_LEFT:  if (cx >= sx) continue; break;
		case WLR_DIRECTION_RIGHT: if (cx <= sx) continue; break;
		case WLR_DIRECTION_UP:    if (cy >= sy) continue; break;
		case WLR_DIRECTION_DOWN:  if (cy <= sy) continue; break;
		default: return;
		}

		dist = (double)(cx - sx) * (cx - sx) + (double)(cy - sy) * (cy - sy);
		if (dist < bestdist) {
			bestdist = dist;
			other = c;
		}
	}

	if (!other)
		return;

	if (selmon->lt[selmon->sellt]->arrange == dwindle) {
		int ti = current_tag_idx(selmon);
		DwindleNode **root = &selmon->dwindle_root[ti];
		if (*root) {
			DwindleNode *leaf_sel   = dwindle_find_leaf(*root, sel);
			DwindleNode *leaf_other = dwindle_find_leaf(*root, other);
			if (leaf_sel && leaf_other) {
				leaf_sel->client   = other;
				leaf_other->client = sel;
				int e = (selmon->gaps && cfg.appearance.gaps) ? (int)cfg.appearance.gaps : 0;
				(*root)->box = (struct wlr_box){
					selmon->w.x + e,
					selmon->w.y + e,
					MAX(1, selmon->w.width  - 2 * e),
					MAX(1, selmon->w.height - 2 * e),
				};
				dwindle_recalc(*root, e, dwindle_ratio(selmon));
			}
		}
	} else {
		struct wlr_box tmp = sel->geom;
		resize(sel,   other->geom, 0);
		resize(other, tmp,         0);
	}

	focusclient(sel, 1);
	printstatus();
}

void
toggletag(const Arg *arg)
{
	uint32_t newtags;
	Client *sel = dragtarget();

	if (!sel)
		sel = focustop(selmon);
	if (!sel || !(newtags = sel->tags ^ (arg->ui & TAGMASK)))
		return;

	dwindle_remove_client(sel);
	sel->tags = newtags;
	focusclient(focustop(selmon), 1);
	arrange(selmon);
	printstatus();
}

void
toggleview(const Arg *arg)
{
	uint32_t newtagset, oldtags;
	if (!(newtagset = selmon ? selmon->tagset[selmon->seltags] ^ (arg->ui & TAGMASK) : 0))
		return;

	oldtags = selmon->tagset[selmon->seltags];
	selmon->tagset[selmon->seltags] = newtagset;
	{
		Client *drag = dragtarget();

		/* Keep the dragged window on the new view, like view(). */
		if (drag)
			drag->tags = newtagset;
	}
	anim_tag_switch(selmon, oldtags, newtagset);
	focusclient(focustop(selmon), 1);
	arrange(selmon);
	anim_tag_finish_pending(selmon);
	printstatus();
}

void
unlocksession(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, unlock);
	destroylock(lock, 1);
}

void
unmaplayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, unmap);

	l->mapped = 0;
	wlr_scene_node_set_enabled(&l->scene->node, 0);
	if (l == exclusive_focus)
		exclusive_focus = NULL;
	if (l->layer_surface->output && (l->mon = l->layer_surface->output->data))
		arrangelayers(l->mon);
	if (l->layer_surface->surface == seat->keyboard_state.focused_surface)
		focusclient(focustop(selmon), 1);
	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
unmapnotify(struct wl_listener *listener, void *data)
{
	/* Called when the surface is unmapped, and should no longer be shown. */
	Client *c = wl_container_of(listener, c, unmap);
	if (c == grabc) {
		cursor_mode = CurNormal;
		grabc = NULL;
	}

	if (client_is_unmanaged(c)) {
		if (c == exclusive_focus) {
			exclusive_focus = NULL;
			focusclient(focustop(selmon), 1);
		}
	} else {
		wl_list_remove(&c->link);
		dwindle_remove_client(c);
		/* snapshot the closing window while its tree still exists */
		if (cfg.animations.enabled)
			anim_fadeout_close(c);
		setmon(c, NULL, 0);
		wl_list_remove(&c->flink);
	}

	wlr_scene_node_destroy(&c->scene->node);
	printstatus();
	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
updatemons(struct wl_listener *listener, void *data)
{
	/*
	 * Called whenever the output layout changes: adding or removing a
	 * monitor, changing an output's mode or position, etc. This is where
	 * the change officially happens and we update geometry, window
	 * positions, focus, and the stored configuration in wlroots'
	 * output-manager implementation.
	 */
	struct wlr_output_configuration_v1 *config
			= wlr_output_configuration_v1_create();
	Client *c;
	struct wlr_output_configuration_head_v1 *config_head;
	Monitor *m;

	/* First remove from the layout the disabled monitors */
	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled || m->asleep)
			continue;
		config_head = wlr_output_configuration_head_v1_create(config, m->wlr_output);
		config_head->state.enabled = 0;
		/* Remove this output from the layout to avoid cursor enter inside it */
		wlr_output_layout_remove(output_layout, m->wlr_output);
		closemon(m);
		m->m = m->w = (struct wlr_box){0};
	}
	/* Insert outputs that need to */
	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled
				&& !wlr_output_layout_get(output_layout, m->wlr_output))
			wlr_output_layout_add_auto(output_layout, m->wlr_output);
	}

	/* Now that we update the output layout we can get its box */
	wlr_output_layout_get_box(output_layout, NULL, &sgeom);

	wlr_scene_node_set_position(&root_bg->node, sgeom.x, sgeom.y);
	wlr_scene_rect_set_size(root_bg, sgeom.width, sgeom.height);

	/* Make sure the clients are hidden when dwl is locked */
	wlr_scene_node_set_position(&locked_bg->node, sgeom.x, sgeom.y);
	wlr_scene_rect_set_size(locked_bg, sgeom.width, sgeom.height);

	wl_list_for_each(m, &mons, link) {
		if (!m->wlr_output->enabled)
			continue;
		config_head = wlr_output_configuration_head_v1_create(config, m->wlr_output);

		/* Get the effective monitor geometry to use for surfaces */
		wlr_output_layout_get_box(output_layout, m->wlr_output, &m->m);
		m->w = m->m;
		wlr_scene_output_set_position(m->scene_output, m->m.x, m->m.y);

		wlr_scene_node_set_position(&m->fullscreen_bg->node, m->m.x, m->m.y);
		wlr_scene_rect_set_size(m->fullscreen_bg, m->m.width, m->m.height);

		if (m->lock_surface) {
			struct wlr_scene_tree *scene_tree = m->lock_surface->surface->data;
			wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
			wlr_session_lock_surface_v1_configure(m->lock_surface, m->m.width, m->m.height);
		}

		/* Calculate the effective monitor geometry to use for clients */
		arrangelayers(m);
		/* Don't move clients to the left output when plugging monitors */
		arrange(m);
		/* make sure fullscreen clients have the right size */
		if ((c = focustop(m)) && c->isfullscreen)
			resize(c, m->m, 0);

		/* Try to re-set the gamma LUT when updating monitors,
		 * it's only really needed when enabling a disabled output, but meh. */
		m->gamma_lut_changed = 1;

		config_head->state.x = m->m.x;
		config_head->state.y = m->m.y;

		if (!selmon) {
			selmon = m;
		}
	}

	if (selmon && selmon->wlr_output->enabled) {
		wl_list_for_each(c, &clients, link) {
			if (!c->mon && client_surface(c)->mapped)
				setmon(c, selmon, c->tags);
		}
		focusclient(focustop(selmon), 1);
		if (selmon->lock_surface) {
			client_notify_enter(selmon->lock_surface->surface,
					wlr_seat_get_keyboard(seat));
			client_activate_surface(selmon->lock_surface->surface, 1);
		}
	}

	wlr_cursor_move(cursor, NULL, 0, 0);

	wlr_output_manager_v1_set_configuration(output_mgr, config);
}

void
updatetitle(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_title);
	if (c == focustop(c->mon))
		printstatus();
}

void
urgent(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_activation_v1_request_activate_event *event = data;
	Client *c = NULL;
	toplevel_from_wlr_surface(event->surface, &c, NULL);
	if (!c || c == focustop(c->mon))
		return;

	c->isurgent = 1;
	printstatus();

	if (client_surface(c)->mapped)
		client_set_border_color(c, cfg.appearance.inner_urgent_color, cfg.appearance.outer_urgent_color);
}

void
view(const Arg *arg)
{
	uint32_t oldtags;

	if (!selmon || (arg->ui & TAGMASK) == selmon->tagset[selmon->seltags])
		return;
	oldtags = selmon->tagset[selmon->seltags];
	/* Mid-drag tag/view takes the window along. */
	if (arg->ui & TAGMASK) {
		Client *drag = dragtarget();
		if (drag)
			drag->tags = arg->ui & TAGMASK;
	}
	selmon->seltags ^= 1; /* toggle sel tagset */
	if (arg->ui & TAGMASK)
		selmon->tagset[selmon->seltags] = arg->ui & TAGMASK;
	anim_tag_switch(selmon, oldtags, selmon->tagset[selmon->seltags]);
	focusclient(focustop(selmon), 1);
	arrange(selmon);
	anim_tag_finish_pending(selmon);
	printstatus();
}

void
virtualkeyboard(struct wl_listener *listener, void *data)
{
	struct wlr_virtual_keyboard_v1 *kb = data;
	/* virtual keyboards shouldn't share keyboard group */
	KeyboardGroup *group = createkeyboardgroup();
	/* Set the keymap to match the group keymap */
	wlr_keyboard_set_keymap(&kb->keyboard, group->wlr_group->keyboard.keymap);
	LISTEN(&kb->keyboard.base.events.destroy, &group->destroy, destroykeyboardgroup);

	/* Add the new keyboard to the group */
	wlr_keyboard_group_add_keyboard(group->wlr_group, &kb->keyboard);
}

void
virtualpointer(struct wl_listener *listener, void *data)
{
	struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
	struct wlr_input_device *device = &event->new_pointer->pointer.base;

	wlr_cursor_attach_input_device(cursor, device);
	if (event->suggested_output)
		wlr_cursor_map_input_to_output(cursor, device, event->suggested_output);
}

Monitor *
xytomon(double x, double y)
{
	struct wlr_output *o = wlr_output_layout_output_at(output_layout, x, y);
	return o ? o->data : NULL;
}

void
xytonode(double x, double y, struct wlr_surface **psurface,
		Client **pc, LayerSurface **pl, double *nx, double *ny)
{
	struct wlr_scene_node *node, *pnode;
	struct wlr_surface *surface = NULL;
	Client *c = NULL;
	LayerSurface *l = NULL;
	int layer;

	for (layer = NUM_LAYERS - 1; !surface && layer >= 0; layer--) {
		if (!(node = wlr_scene_node_at(&layers[layer]->node, x, y, nx, ny)))
			continue;

		if (node->type == WLR_SCENE_NODE_BUFFER) {
			/* Fadeout snapshots place bare buffers in the layer trees;
			 * they own no wlr_scene_surface (B12). */
			struct wlr_scene_surface *scene_surface =
					wlr_scene_surface_try_from_buffer(
					wlr_scene_buffer_from_node(node));
			if (scene_surface)
				surface = scene_surface->surface;
		}
		/* Walk the tree to find a node that knows the client */
		for (pnode = node; pnode && !c; pnode = &pnode->parent->node)
			c = pnode->data;
		if (c && c->type == LayerShell) {
			c = NULL;
			l = pnode->data;
		}
	}

	if (psurface) *psurface = surface;
	if (pc) *pc = c;
	if (pl) *pl = l;
}


#ifdef XWAYLAND
void
activatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, activate);

	/* Only "managed" windows can be activated */
	if (!client_is_unmanaged(c))
		wlr_xwayland_surface_activate(c->surface.xwayland, 1);
}

void
associatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, associate);

	LISTEN(&client_surface(c)->events.map, &c->map, mapnotify);
	LISTEN(&client_surface(c)->events.unmap, &c->unmap, unmapnotify);
}

void
configurex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, configure);
	struct wlr_xwayland_surface_configure_event *event = data;
	if (!client_surface(c) || !client_surface(c)->mapped) {
		wlr_xwayland_surface_configure(c->surface.xwayland,
				event->x, event->y, event->width, event->height);
		return;
	}
	if (client_is_unmanaged(c)) {
		wlr_scene_node_set_position(&c->scene->node, event->x, event->y);
		wlr_xwayland_surface_configure(c->surface.xwayland,
				event->x, event->y, event->width, event->height);
		return;
	}
	if ((c->isfloating && c != grabc) || !c->mon->lt[c->mon->sellt]->arrange) {
		resize(c, (struct wlr_box){.x = event->x - c->bw,
				.y = event->y - c->bw, .width = event->width + c->bw * 2,
				.height = event->height + c->bw * 2}, 0);
	} else {
		arrange(c->mon);
	}
}

void
createnotifyx11(struct wl_listener *listener, void *data)
{
	struct wlr_xwayland_surface *xsurface = data;
	Client *c;

	/* Allocate a Client for this surface */
	c = xsurface->data = ecalloc(1, sizeof(*c));
	c->surface.xwayland = xsurface;
	c->type = X11;
	if (client_is_unmanaged(c)) {
		c->ibw = c->obw = c->bw = 0;
	} else {
		c->ibw = cfg.appearance.inner_border_px;
		c->obw = cfg.appearance.outer_border_px;
		c->bw  = c->ibw + c->obw;
	}

	/* Listen to the various events it can emit */
	LISTEN(&xsurface->events.associate, &c->associate, associatex11);
	LISTEN(&xsurface->events.destroy, &c->destroy, destroynotify);
	LISTEN(&xsurface->events.dissociate, &c->dissociate, dissociatex11);
	LISTEN(&xsurface->events.request_activate, &c->activate, activatex11);
	LISTEN(&xsurface->events.request_configure, &c->configure, configurex11);
	LISTEN(&xsurface->events.request_fullscreen, &c->fullscreen, fullscreennotify);
	LISTEN(&xsurface->events.set_hints, &c->set_hints, sethints);
	LISTEN(&xsurface->events.set_title, &c->set_title, updatetitle);
}

void
dissociatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, dissociate);
	wl_list_remove(&c->map.link);
	wl_list_remove(&c->unmap.link);
}

void
sethints(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_hints);
	struct wlr_surface *surface = client_surface(c);
	if (c == focustop(c->mon) || !c->surface.xwayland->hints)
		return;

	c->isurgent = xcb_icccm_wm_hints_get_urgency(c->surface.xwayland->hints);
	printstatus();

	if (c->isurgent && surface && surface->mapped)
		client_set_border_color(c, cfg.appearance.inner_urgent_color, cfg.appearance.outer_urgent_color);
}

void
xwaylandready(struct wl_listener *listener, void *data)
{
	struct wlr_xcursor *xcursor;
	struct wlr_xcursor_image *image;

	/* assign the one and only seat */
	wlr_xwayland_set_seat(xwayland, seat);

	/* Set the default XWayland cursor to match the rest of vindle. */
	if ((xcursor = wlr_xcursor_manager_get_xcursor(cursor_mgr, "default", 1))) {
		image = xcursor->images[0];
		wlr_xwayland_set_cursor(xwayland,
				wlr_xcursor_image_get_buffer(image),
				image->hotspot_x, image->hotspot_y);
	}
}
#endif

int
main(int argc, char *argv[])
{
	char *startup_cmd = NULL;
	int c;

	while ((c = getopt(argc, argv, "c:s:hdv")) != -1) {
		switch (c) {
		case 'c':
		{
			struct stat st;
			if (stat(optarg, &st) < 0) {
				if (errno == ENOENT)
					die("error: config file '%s' does not exist", optarg);
				die("error: config file '%s': %s", optarg, strerror(errno));
			}
			if (S_ISDIR(st.st_mode))
				die("error: config file '%s' is a directory, expected a regular file", optarg);
			if (access(optarg, R_OK) < 0)
				die("error: config file '%s' is not readable (permission denied)", optarg);
			custom_cfg_path = optarg;
			break;
		}
		case 's':
			startup_cmd = optarg;
			break;
		case 'd':
			cfg.log_level = WLR_DEBUG; /* override before setup() */
			break;
		case 'v':
			die("vindle " VERSION);
		default:
			goto usage;
		}
	}
	if (optind < argc)
		goto usage;

	/* Wayland requires XDG_RUNTIME_DIR for creating its communications socket */
	if (!getenv("XDG_RUNTIME_DIR"))
		die("XDG_RUNTIME_DIR must be set");
	setup();
	run(startup_cmd);
	cleanup();
	return EXIT_SUCCESS;

usage:
	die("Usage: %s [-v] [-d] [-s startup command] [-c config file]", argv[0]);
}

