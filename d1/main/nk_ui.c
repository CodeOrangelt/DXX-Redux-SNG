/*
 * Nuklear-based replacement UI for the netgame "Advanced options" and
 * "Hosting setup" screens, and everything reachable from them (Objects
 * Allowed, Start Mission With Weapons, Static Weapons) -- see nk_ui.h. This
 * is a new, separate UI shell that coexists with the legacy newmenu system
 * (still used for non-OGL builds, see the #ifdef OGL split in
 * net_udp_setup_game()) rather than replacing it outright.
 *
 * OpenGL-only: draws into the same GL context the OGL video backend
 * (d1/arch/ogl/gr.c) already owns.
 *
 * This project targets SDL 1.2 (see d1/vcpkg.json), not SDL2 -- despite
 * some SDL2-shaped #if SDL_VERSION_ATLEAST(2,0,0) branches elsewhere in the
 * OGL backend, those never compile in this build. Nuklear's own upstream
 * reference backend (demo/sdl_opengl2) is SDL2-only (SDL_Window, unified
 * SDL_TEXTINPUT/SDL_MOUSEWHEEL events, clipboard API), so rather than vendor
 * that, this file has its own small SDL1.2 + fixed-function-GL2 backend:
 * the GL2 draw-command rendering and font atlas upload are copied from
 * Nuklear's reference implementation (that part has no SDL dependency at
 * all), and the input/window plumbing is written against SDL1.2's actual
 * API (SDL_GetVideoSurface, button-event mouse wheel, keysym.unicode text
 * input, no clipboard support).
 */

#include <SDL.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>

// GLEW must be the first GL header included in the translation unit, or its
// own include guard rejects a plain <GL/gl.h> included ahead of it.
#include <GL/glew.h>
#if defined(__APPLE__) && defined(__MACH__)
#include <OpenGL/gl.h>
#else
#ifdef OGLES
#include <GLES/gl.h>
#else
#include <GL/gl.h>
#endif
#endif

#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_STANDARD_IO
#define NK_INCLUDE_STANDARD_VARARGS
#define NK_INCLUDE_DEFAULT_ALLOCATOR
#define NK_INCLUDE_VERTEX_BUFFER_OUTPUT
#define NK_INCLUDE_FONT_BAKING
#define NK_INCLUDE_DEFAULT_FONT
#define NK_IMPLEMENTATION
#include "nuklear/nuklear.h"
#include <math.h>

// Panels sized by fixed fractions clipped long labels. These wrappers record
// how wide each label wants to be as it is drawn; the next frame's panel is
// sized from that. See nk_ui_note().
static void nk_ui_note(const char *text, float extra_rows);
#define NK_UI_ROUNDING 3.0f
#define NK_UI_TOGGLE_EXTRA_ROWS 2.0f
#define NK_UI_LABEL_EXTRA_ROWS 0.5f
#define NK_UI_PROPERTY_EXTRA_ROWS 6.0f
#define nk_checkbox_label(ctx, label, active) (nk_ui_note((label), NK_UI_TOGGLE_EXTRA_ROWS), nk_checkbox_label((ctx), (label), (active)))
#define nk_option_label(ctx, label, active) (nk_ui_note((label), NK_UI_TOGGLE_EXTRA_ROWS), nk_option_label((ctx), (label), (active)))
#define nk_button_label(ctx, label) (nk_ui_note((label), NK_UI_TOGGLE_EXTRA_ROWS), nk_button_label((ctx), (label)))
#define nk_label(ctx, text, align) (nk_ui_note((text), NK_UI_LABEL_EXTRA_ROWS), nk_label((ctx), (text), (align)))
#define nk_property_int(ctx, name, min, val, max, step, inc) (nk_ui_note((name), NK_UI_PROPERTY_EXTRA_ROWS), nk_property_int((ctx), (name), (min), (val), (max), (step), (inc)))

#include "pstypes.h"
#include "game.h"
#include "multi.h"
#include "net_udp.h"
#include "timer.h"
#include "player.h"
#include "gameseq.h"
#include "mission.h"
#include "text.h"
#include "playsave.h"
#include "gauges.h"
#include "weapon.h"
#include "powerup.h"
#include "laser.h"
#include "config.h"
#include "menu.h"
#include "gr.h"
#include "ogl_init.h"
#include "mouse.h"
#include "event.h"
#include "args.h"
#include "window.h"
#include "newmenu.h"
#include "gamefont.h"
#include "nk_ui.h"
#include "shotimg.h"
#include "vers_id.h"
#include "physfsx.h"
#include "duelbot.h"

// Declared in mouse.h. Without touching this, the cursor-autohide timer in
// mouse_cursor_autohide() (driven by event_poll(), which we bypass with our
// own SDL_PollEvent loop) goes stale while a Nuklear modal is open -- as
// soon as control returns to the legacy menu system afterwards, its next
// event_poll() sees a long-stale timestamp and immediately hides the cursor
// again. We deliberately do NOT call the game's full mouse_button_handler /
// mouse_motion_handler here instead: those call event_send(), which would
// dispatch synthetic input to whatever legacy window is still on the stack
// underneath this modal.

extern void mouse_cursor_autohide(void);
extern void net_udp_init(void);
extern void net_udp_close(void);
extern int net_udp_start_game(void);

#define NK_UI_WINDOW_ALPHA 255
#define NK_UI_HEADER_ALPHA 255
// Metrics follow the baked Descent font and screen size -- see nk_ui_sync_fonts().
static int s_row_h = 26;
static int s_chrome_h = 70;
#define NK_UI_ROW_HEIGHT s_row_h
#define NK_UI_MENU_CHROME_HEIGHT s_chrome_h
#define NK_UI_MENU_MAX_HEIGHT_FRAC 0.9f
#define NK_UI_MENU_WIDTH_FRAC 0.6f
#define NK_UI_TABLE_WIDTH_FRAC 0.8f
#define NK_UI_MENU_MIN_WIDTH_ROWS 14
#define NK_UI_DIM_ALPHA 0.6f

// One accent family per entry: the base accent, a lit version for hover and
// headings, a sunk version for borders and pressed widgets, and the panel
// tint that the window, header and shadowed widgets are built from. Picked
// by the player; see nk_ui_set_menu_color().
static const struct
{
	const char *name;
	struct nk_color accent, bright, dim, tint;
} s_menu_colors[] = {
	{ "Blue",   { 64, 140, 232, 255}, {120, 186, 255, 255}, { 34,  86, 160, 255}, { 12,  15,  22, 255} },
	{ "Teal",   { 40, 176, 176, 255}, { 96, 226, 226, 255}, { 20, 108, 110, 255}, {  9,  20,  22, 255} },
	{ "Green",  { 72, 184,  88, 255}, {130, 232, 142, 255}, { 36, 112,  48, 255}, { 11,  20,  13, 255} },
	{ "Amber",  {226, 150,  40, 255}, {255, 196,  96, 255}, {150,  92,  18, 255}, { 22,  17,  10, 255} },
	{ "Red",    {214,  70,  62, 255}, {255, 126, 112, 255}, {140,  36,  32, 255} ,{ 22,  11,  11, 255} },
	{ "Purple", {150, 104, 232, 255}, {192, 158, 255, 255}, { 88,  56, 154, 255}, { 16,  13,  24, 255} },
	{ "Pink",   {222,  92, 168, 255}, {255, 146, 206, 255}, {146,  44, 108, 255}, { 22,  11,  18, 255} },
	{ "Steel",  {150, 166, 190, 255}, {206, 218, 236, 255}, { 84,  96, 116, 255}, { 15,  17,  20, 255} }
};

#define NK_UI_MENU_COLOR_COUNT ((int)(sizeof(s_menu_colors) / sizeof(s_menu_colors[0])))

static int s_menu_color = 0;

#define NK_UI_ACCENT (s_menu_colors[s_menu_color].accent)
#define NK_UI_ACCENT_BRIGHT (s_menu_colors[s_menu_color].bright)
#define NK_UI_ACCENT_DIM (s_menu_colors[s_menu_color].dim)
#define NK_UI_TITLE_TEXT (s_menu_colors[s_menu_color].bright)

// Mixes the accent tint into a neutral grey so every panel surface shifts
// with the chosen colour instead of staying blue.
// Blends `a` toward `b`; 0 is all `a`, 256 is all `b`.
static struct nk_color nk_ui_mix(struct nk_color a, struct nk_color b, int t)
{
	struct nk_color out;

	out.r = (nk_byte)((a.r * (256 - t) + b.r * t) >> 8);
	out.g = (nk_byte)((a.g * (256 - t) + b.g * t) >> 8);
	out.b = (nk_byte)((a.b * (256 - t) + b.b * t) >> 8);
	out.a = 255;
	return out;
}

static struct nk_color nk_ui_shade(int level)
{
	struct nk_color tint = s_menu_colors[s_menu_color].tint;

	return nk_rgba(min(255, tint.r + level), min(255, tint.g + level), min(255, tint.b + level), 255);
}

static struct nk_context s_ctx_storage;
static struct nk_context *s_ctx = NULL;
static int s_initialized = 0;

#define NK_UI_MAX_PANELS 16

// The panels built into the frame that has not been presented yet.
static const void *s_frame_panels[NK_UI_MAX_PANELS];
static int s_frame_panel_count;

// Presents the pending frame when `id` is already in it. A handler can run
// an event loop of its own (a message box, the netgame setup), which redraws
// panels before the frame they were built into was presented, and Nuklear
// aborts when one is built into the same frame twice.
static void nk_ui_claim_panel(const void *id)
{
	int i;

	for (i = 0; i < s_frame_panel_count; i++)
		if (s_frame_panels[i] == id)
		{
			nk_ui_flush();
			break;
		}
	if (s_frame_panel_count < NK_UI_MAX_PANELS)
		s_frame_panels[s_frame_panel_count++] = id;
}

struct nk_ui_vertex
{
	float position[2];
	float uv[2];
	nk_byte col[4];
};

static struct
{
	struct nk_buffer cmds;
	struct nk_draw_null_texture tex_null;
	GLuint font_tex;
} s_device;

static struct nk_font_atlas s_atlas;

// Redraws whatever the game window stack shows (menu backdrop, in-game view)
// so the translucent Nuklear panels have something live to blend over.
// Nuklear frees every window that was not begun since the last nk_clear(),
// and nk_clear() runs at the end of each render. Rendering once per panel
// therefore destroyed and rebuilt every other panel each frame, losing
// scroll positions and collapsed-section state. So panels stacked in one
// frame are all built first and only the front one renders, giving the
// whole stack a single nk_clear().
static int s_drawing_underneath = 0;

// Set once any panel has been built but not yet presented. Panels built in
// one pass must all reach the same nk_clear(), so presenting is a separate
// step: the window system flushes through nk_ui_flush() after its draw loop,
// and a modal screen flushes its own frame.
static int s_panels_pending = 0;

static void nk_ui_draw_underlying_windows(void)
{
	d_event draw_event;
	window *wind;

	draw_event.type = EVENT_WINDOW_DRAW;
	s_drawing_underneath = 1;
	for (wind = window_get_first(); wind; wind = window_get_next(wind))
	{
		if (window_is_visible(wind))
			window_send_event(wind, &draw_event);
	}
	s_drawing_underneath = 0;
}

static void nk_ui_upload_atlas(const void *image, int width, int height)
{
	glGenTextures(1, &s_device.font_tex);
	glBindTexture(GL_TEXTURE_2D, s_device.font_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)width, (GLsizei)height, 0,
		GL_RGBA, GL_UNSIGNED_BYTE, image);
}

// Draws the accumulated Nuklear draw commands via fixed-function GL2
// (vertex arrays, no shaders) -- ported from Nuklear's own reference
// SDL2+GL2 backend (demo/sdl_opengl2/nuklear_sdl_gl2.h), which has no SDL
// dependency in this half.
static int s_dim_next = 0;

// Darkens everything drawn so far -- the game, or a parent panel -- so the
// panel about to render reads as the active one.
static void nk_ui_draw_dim(int width, int height)
{
	glDisable(GL_TEXTURE_2D);
	glColor4f(0.0f, 0.0f, 0.0f, NK_UI_DIM_ALPHA);
	glBegin(GL_QUADS);
		glVertex2f(0.0f, 0.0f);
		glVertex2f((float)width, 0.0f);
		glVertex2f((float)width, (float)height);
		glVertex2f(0.0f, (float)height);
	glEnd();
	glEnable(GL_TEXTURE_2D);
}

static void nk_ui_render(enum nk_anti_aliasing aa, int width, int height)
{
	mouse_touch_cursor_time();
	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TRANSFORM_BIT | GL_VIEWPORT_BIT);
	glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DEPTH_TEST);
	glEnable(GL_SCISSOR_TEST);
	glEnable(GL_BLEND);
	glEnable(GL_TEXTURE_2D);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	glViewport(0, 0, (GLsizei)width, (GLsizei)height);
	glMatrixMode(GL_PROJECTION);
	glPushMatrix();
	glLoadIdentity();
	glOrtho(0.0f, width, height, 0.0f, -1.0f, 1.0f);
	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glLoadIdentity();

	if (s_dim_next)
		nk_ui_draw_dim(width, height);
	s_dim_next = 0;

	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	{
		GLsizei vs = sizeof(struct nk_ui_vertex);
		size_t vp = offsetof(struct nk_ui_vertex, position);
		size_t vt = offsetof(struct nk_ui_vertex, uv);
		size_t vc = offsetof(struct nk_ui_vertex, col);

		const struct nk_draw_command *cmd;
		const nk_draw_index *offset = NULL;
		struct nk_buffer vbuf, ebuf;

		struct nk_convert_config config;
		static const struct nk_draw_vertex_layout_element vertex_layout[] = {
			{NK_VERTEX_POSITION, NK_FORMAT_FLOAT, NK_OFFSETOF(struct nk_ui_vertex, position)},
			{NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT, NK_OFFSETOF(struct nk_ui_vertex, uv)},
			{NK_VERTEX_COLOR, NK_FORMAT_R8G8B8A8, NK_OFFSETOF(struct nk_ui_vertex, col)},
			{NK_VERTEX_LAYOUT_END}
		};
		memset(&config, 0, sizeof(config));
		config.vertex_layout = vertex_layout;
		config.vertex_size = sizeof(struct nk_ui_vertex);
		config.vertex_alignment = NK_ALIGNOF(struct nk_ui_vertex);
		config.tex_null = s_device.tex_null;
		config.circle_segment_count = 22;
		config.curve_segment_count = 22;
		config.arc_segment_count = 22;
		config.global_alpha = 1.0f;
		config.shape_AA = aa;
		config.line_AA = aa;

		nk_buffer_init_default(&vbuf);
		nk_buffer_init_default(&ebuf);
		nk_convert(s_ctx, &s_device.cmds, &vbuf, &ebuf, &config);

		{
			const void *vertices = nk_buffer_memory_const(&vbuf);
			glVertexPointer(2, GL_FLOAT, vs, (const void *)((const nk_byte *)vertices + vp));
			glTexCoordPointer(2, GL_FLOAT, vs, (const void *)((const nk_byte *)vertices + vt));
			glColorPointer(4, GL_UNSIGNED_BYTE, vs, (const void *)((const nk_byte *)vertices + vc));
		}

		offset = (const nk_draw_index *)nk_buffer_memory_const(&ebuf);
		nk_draw_foreach(cmd, s_ctx, &s_device.cmds)
		{
			if (!cmd->elem_count) continue;
			glBindTexture(GL_TEXTURE_2D, (GLuint)cmd->texture.id);
			glScissor(
				(GLint)cmd->clip_rect.x,
				(GLint)(height - (GLint)(cmd->clip_rect.y + cmd->clip_rect.h)),
				(GLint)cmd->clip_rect.w,
				(GLint)cmd->clip_rect.h);
			glDrawElements(GL_TRIANGLES, (GLsizei)cmd->elem_count, GL_UNSIGNED_SHORT, offset);
			offset += cmd->elem_count;
		}
		nk_clear(s_ctx);
		nk_buffer_clear(&s_device.cmds);
		nk_buffer_free(&vbuf);
		nk_buffer_free(&ebuf);
	}

	glMatrixMode(GL_MODELVIEW);
	glPopMatrix();
	glMatrixMode(GL_PROJECTION);
	glPopMatrix();
	glPopClientAttrib();
	glPopAttrib();
}

// Set on an Escape keydown, consumed and cleared by nk_ui_frame() after
// input handling each frame: Nuklear's own NK_KEY_TEXT_RESET_MODE binding
// for Escape only affects an active text-edit widget, so it doesn't give us
// a general "close this screen" behavior on its own -- nk_ui_frame() treats
// this the same as clicking Back/Cancel.
static int s_escape_pressed = 0;

// Same idea for Enter (accepts the modal screen) and for scrolling, which the
// modal frame applies itself: Nuklear's own wheel handling didn't scroll
// these tall panels reliably. Wheel steps only apply if Nuklear didn't
// already scroll; arrow keys always do.
static int s_enter_pressed = 0;
static int s_wheel_steps = 0;
static int s_arrow_steps = 0;

#define NK_UI_NAV_MAX		512

struct nk_ui_nav_slot
{
	struct nk_rect r;
	int kind;
};

static struct
{
	const void *screen;
	int on, collecting, shown, reveal, focus, count, prev_count;
	int step_x, step_y, adjust, activate, wants_arrows, grabbed;
	struct nk_ui_nav_slot slots[NK_UI_NAV_MAX], prev[NK_UI_NAV_MAX];
} s_nav = { NULL, 0, 0, 0, 0, -1 };

static void nk_ui_more_below(struct nk_context *ctx);
static void nk_ui_drop_empty_row(struct nk_context *ctx);

// Claims this frame's arrow steps for a list, leaving none for the scroller.
static int nk_ui_take_arrow_steps(void)
{
	int steps = s_arrow_steps;

	s_arrow_steps = 0;
	s_nav.wants_arrows = 1;		// a list screen keeps the arrows
	return steps;
}

// Moves `selected` by the arrow steps and keeps it inside [0, count).
static void nk_ui_step_selection(int *selected, int count)
{
	if (count < 1)
		return;
	*selected += nk_ui_take_arrow_steps();
	if (*selected < 0)
		*selected = 0;
	if (*selected >= count)
		*selected = count - 1;
}
#define NK_UI_SCROLL_ROWS_PER_STEP 3

// SDL1.2 input bridge: keyboard (with keysym.unicode for text entry, already
// enabled globally via SDL_EnableUNICODE(1) in arch/sdl/key.c), mouse
// motion/buttons, and wheel-as-buttons (SDL1.2 has no separate wheel event).
// No clipboard support -- SDL1.2 has no clipboard text API to bridge.
static void nk_ui_handle_event(SDL_Event *evt)
{

	struct nk_context *ctx = s_ctx;
	int ctrl_down = SDL_GetModState() & KMOD_CTRL;

	switch (evt->type)
	{
		case SDL_KEYUP:
		case SDL_KEYDOWN:
		{
			int down = evt->type == SDL_KEYDOWN;
			switch (evt->key.keysym.sym)
			{
				case SDLK_LALT: case SDLK_RALT: nk_input_key(ctx, NK_KEY_ALT, down); break;
				case SDLK_LSHIFT: case SDLK_RSHIFT: nk_input_key(ctx, NK_KEY_SHIFT, down); break;
				case SDLK_DELETE: nk_input_key(ctx, NK_KEY_DEL, down); break;
				case SDLK_KP_ENTER: case SDLK_RETURN:
						nk_input_key(ctx, NK_KEY_ENTER, down);
						if (down)
							s_enter_pressed = 1;
						break;
				case SDLK_TAB: nk_input_key(ctx, NK_KEY_TAB, down); break;
				case SDLK_BACKSPACE: nk_input_key(ctx, NK_KEY_BACKSPACE, down); break;
				case SDLK_HOME: nk_input_key(ctx, NK_KEY_TEXT_START, down); nk_input_key(ctx, NK_KEY_SCROLL_START, down); break;
				case SDLK_END: nk_input_key(ctx, NK_KEY_TEXT_END, down); nk_input_key(ctx, NK_KEY_SCROLL_END, down); break;
				case SDLK_PAGEDOWN: nk_input_key(ctx, NK_KEY_SCROLL_DOWN, down); break;
				case SDLK_PAGEUP: nk_input_key(ctx, NK_KEY_SCROLL_UP, down); break;
				case SDLK_z: nk_input_key(ctx, NK_KEY_TEXT_UNDO, down && ctrl_down); break;
				case SDLK_r: nk_input_key(ctx, NK_KEY_TEXT_REDO, down && ctrl_down); break;
				case SDLK_c: nk_input_key(ctx, NK_KEY_COPY, down && ctrl_down); break;
				case SDLK_v: nk_input_key(ctx, NK_KEY_PASTE, down && ctrl_down); break;
				case SDLK_x: nk_input_key(ctx, NK_KEY_CUT, down && ctrl_down); break;
				case SDLK_b: nk_input_key(ctx, NK_KEY_TEXT_LINE_START, down && ctrl_down); break;
				case SDLK_e: nk_input_key(ctx, NK_KEY_TEXT_LINE_END, down && ctrl_down); break;
				case SDLK_UP:
						nk_input_key(ctx, NK_KEY_UP, down);
						if (down)
							s_arrow_steps--, s_nav.step_y--;
						break;
				case SDLK_DOWN:
						nk_input_key(ctx, NK_KEY_DOWN, down);
						if (down)
							s_arrow_steps++, s_nav.step_y++;
						break;
				case SDLK_ESCAPE:
					nk_input_key(ctx, NK_KEY_TEXT_RESET_MODE, down);
					if (down)
						s_escape_pressed = 1;
					break;
				case SDLK_a: if (ctrl_down) nk_input_key(ctx, NK_KEY_TEXT_SELECT_ALL, down); break;
				case SDLK_LEFT:
					if (down)
						s_nav.step_x--;
					if (ctrl_down) nk_input_key(ctx, NK_KEY_TEXT_WORD_LEFT, down);
					else nk_input_key(ctx, NK_KEY_LEFT, down);
					break;
				case SDLK_RIGHT:
					if (down)
						s_nav.step_x++;
					if (ctrl_down) nk_input_key(ctx, NK_KEY_TEXT_WORD_RIGHT, down);
					else nk_input_key(ctx, NK_KEY_RIGHT, down);
					break;
				default: break;
			}
			// Printable text entry -- SDL1.2 populates keysym.unicode when
			// SDL_EnableUNICODE(1) is active (already set globally elsewhere).
			if (down && evt->key.keysym.unicode >= 32 && evt->key.keysym.unicode < 0xF000)
			{
				nk_glyph glyph;
				memset(glyph, 0, sizeof(glyph));
				glyph[0] = (char)(evt->key.keysym.unicode & 0xFF);
				nk_input_glyph(ctx, glyph);
			}
			break;
		}

		case SDL_MOUSEBUTTONUP:
		case SDL_MOUSEBUTTONDOWN:
		{
			int down = evt->type == SDL_MOUSEBUTTONDOWN;
			const int x = evt->button.x, y = evt->button.y;
			switch (evt->button.button)
			{
				case SDL_BUTTON_LEFT: nk_input_button(ctx, NK_BUTTON_LEFT, x, y, down); break;
				case SDL_BUTTON_MIDDLE: nk_input_button(ctx, NK_BUTTON_MIDDLE, x, y, down); break;
				case SDL_BUTTON_RIGHT: nk_input_button(ctx, NK_BUTTON_RIGHT, x, y, down); break;
				case SDL_BUTTON_WHEELUP:
						if (down)
						{
							nk_input_scroll(ctx, nk_vec2(0, 1));
							s_wheel_steps--;
						}
						break;
				case SDL_BUTTON_WHEELDOWN:
						if (down)
						{
							nk_input_scroll(ctx, nk_vec2(0, -1));
							s_wheel_steps++;
						}
						break;
				default: break;
			}
			mouse_touch_cursor_time();
			break;
		}

		case SDL_MOUSEMOTION:
			nk_input_motion(ctx, evt->motion.x, evt->motion.y);
			mouse_touch_cursor_time();
			s_nav.shown = 0;
			break;

		default:
			break;
	}
}

// SNG: keyboard/gamepad focus for the immediate-mode screens. Each wrapped
// widget registers its bounds; arrows move between them by position, Enter
// activates, Left/Right adjust sliders and spinners.
#define NK_UI_NAV_PERP_WEIGHT	3.0f
#define NK_UI_NAV_OUTLINE	2.0f

enum nk_ui_nav_kind { NAV_PRESS, NAV_ADJUST, NAV_CYCLE };	// a cycle takes Left/Right ungrabbed

static int nk_ui_nav_pick(int from, int dx, int dy)
{
	struct nk_vec2 c0, c;
	float best = 1e30f, along, perp, score;
	int i, pick = -1;

	c0 = nk_vec2(s_nav.prev[from].r.x + s_nav.prev[from].r.w / 2, s_nav.prev[from].r.y + s_nav.prev[from].r.h / 2);
	for (i = 0; i < s_nav.prev_count; i++)
	{
		if (i == from)
			continue;
		c = nk_vec2(s_nav.prev[i].r.x + s_nav.prev[i].r.w / 2, s_nav.prev[i].r.y + s_nav.prev[i].r.h / 2);
		along = dx ? (c.x - c0.x) * dx : (c.y - c0.y) * dy;
		perp = dx ? NK_ABS(c.y - c0.y) : NK_ABS(c.x - c0.x);
		if (along < 1.0f)
			continue;
		score = along + perp * NK_UI_NAV_PERP_WEIGHT;
		if (score < best)
			best = score, pick = i;
	}
	return pick;
}

static void nk_ui_nav_move(int dx, int dy)
{
	int next;

	if (s_nav.focus < 0 || s_nav.focus >= s_nav.prev_count)
	{
		s_nav.focus = 0;
		return;
	}
	next = nk_ui_nav_pick(s_nav.focus, dx, dy);
	if (next >= 0)
		s_nav.focus = next;
}

// Before a screen builds: turn this frame's keys into focus moves.
static void nk_ui_nav_begin(const void *screen)
{
	int dx = s_nav.step_x, dy = s_nav.step_y;

	s_nav.step_x = s_nav.step_y = 0;
	s_nav.adjust = 0;
	s_nav.activate = 0;
	if (screen != s_nav.screen)
	{
		s_nav.screen = screen;
		s_nav.focus = -1;
		s_nav.prev_count = 0;
	}
	s_nav.on = !s_nav.wants_arrows && s_nav.prev_count > 0;
	s_nav.wants_arrows = 0;
	s_nav.count = 0;
	if (!s_nav.on)
		return;
	if (dx || dy)
	{
		int kind = s_nav.shown && s_nav.focus >= 0 && s_nav.focus < s_nav.prev_count ? s_nav.prev[s_nav.focus].kind : NAV_PRESS;

		if (dx && !dy && ((kind == NAV_ADJUST && s_nav.grabbed) || kind == NAV_CYCLE))
			s_nav.adjust = dx;
		else if (s_nav.shown)
		{
			s_nav.grabbed = 0;
			nk_ui_nav_move(dx ? (dx > 0 ? 1 : -1) : 0, dx ? 0 : (dy > 0 ? 1 : -1));
		}
		else if (s_nav.focus < 0)
			s_nav.focus = 0;
		s_nav.shown = 1;
		s_nav.reveal = 1;
		s_arrow_steps = 0;
	}
	if (s_nav.shown && s_enter_pressed && s_nav.focus >= 0)
	{
		// a slider takes Left/Right only once grabbed with Enter / pad A
		if (s_nav.focus < s_nav.prev_count && s_nav.prev[s_nav.focus].kind == NAV_ADJUST)
			s_nav.grabbed = !s_nav.grabbed;
		else
			s_nav.activate = 1;
		s_enter_pressed = 0;
	}
}

static void nk_ui_nav_end(void)
{
	memcpy(s_nav.prev, s_nav.slots, sizeof(s_nav.slots[0]) * s_nav.count);
	s_nav.prev_count = s_nav.count;
	if (s_nav.focus >= s_nav.prev_count)
		s_nav.focus = s_nav.prev_count - 1;
	s_nav.on = 0;
	s_nav.activate = 0;
	s_nav.adjust = 0;
}

static void nk_ui_nav_reveal(struct nk_context *ctx, struct nk_rect r)
{
	struct nk_panel *layout = ctx->current->layout;
	struct nk_rect clip;

	while (layout->parent && (layout->flags & NK_WINDOW_NO_SCROLLBAR))
		layout = layout->parent;
	clip = layout->clip;
	if (!s_nav.reveal || !layout->offset_y)
		return;
	s_nav.reveal = 0;
	if (r.y < clip.y)
		*layout->offset_y -= NK_MIN(*layout->offset_y, (nk_uint)(clip.y - r.y));
	else if (r.y + r.h > clip.y + clip.h)
		*layout->offset_y += (nk_uint)(r.y + r.h - clip.y - clip.h);
}

// Registers the next widget; true if it holds the focus.
static int nk_ui_nav_add(struct nk_context *ctx, int kind, struct nk_rect *bounds)
{
	int index;

	if (!s_nav.on && !s_nav.collecting)
		return 0;
	if (s_nav.count >= NK_UI_NAV_MAX)
		return 0;
	*bounds = nk_widget_bounds(ctx);
	index = s_nav.count++;
	s_nav.slots[index].r = *bounds;
	s_nav.slots[index].kind = kind;
	if (!s_nav.on || !s_nav.shown || index != s_nav.focus)
		return 0;
	nk_ui_nav_reveal(ctx, *bounds);
	return 1;
}

static void nk_ui_nav_outline(struct nk_context *ctx, struct nk_rect r)
{
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_color tint = NK_UI_ACCENT;

	tint.a = 40;
	nk_fill_rect(canvas, r, 3.0f, tint);
}

static nk_bool nk_ui_nav_button_label(struct nk_context *ctx, const char *title)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_PRESS, &r);
	nk_bool hit = nk_button_label(ctx, title);

	if (focused)
		nk_ui_nav_outline(ctx, r);
	return hit || (focused && s_nav.activate);
}

static nk_bool nk_ui_nav_button_symbol(struct nk_context *ctx, enum nk_symbol_type symbol)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_PRESS, &r);
	nk_bool hit = nk_button_symbol(ctx, symbol);

	if (focused)
		nk_ui_nav_outline(ctx, r);
	return hit || (focused && s_nav.activate);
}

#define NK_UI_TOGGLE_W_ROWS	1.6f
#define NK_UI_TOGGLE_H_FRAC	0.6f

// SNG: a checkbox drawn as a settings row: label left, switch right, the
// whole row clickable
static nk_bool nk_ui_toggle(struct nk_context *ctx, const char *label, nk_bool *active)
{
	struct nk_rect row, track;
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	const struct nk_user_font *font = ctx->style.font;
	struct nk_input *in = &ctx->input;
	struct nk_color text = ctx->style.text.color;
	float track_h, track_w, knob;
	nk_bool changed = 0;

	nk_ui_note(label, NK_UI_TOGGLE_EXTRA_ROWS);
	if (!nk_widget(&row, ctx))
		return 0;
	if (!(ctx->current->layout->flags & NK_WINDOW_ROM) && nk_input_is_mouse_click_in_rect(in, NK_BUTTON_LEFT, row))
	{
		*active = !*active;
		changed = 1;
	}
	if (nk_input_is_mouse_hovering_rect(in, row))
		nk_fill_rect(canvas, row, NK_UI_ROUNDING, nk_ui_shade(16));
	track_h = row.h * NK_UI_TOGGLE_H_FRAC;
	track_w = track_h * NK_UI_TOGGLE_W_ROWS;
	track = nk_rect(row.x + row.w - track_w - 4.0f, row.y + (row.h - track_h) * 0.5f, track_w, track_h);
	nk_draw_text(canvas, nk_rect(row.x + 4.0f, row.y + (row.h - font->height) * 0.5f, row.w - track_w - 12.0f, font->height),
		label, nk_strlen(label), font, nk_rgba(0, 0, 0, 0), text);
	nk_fill_rect(canvas, track, track_h * 0.5f, *active ? NK_UI_ACCENT_DIM : nk_ui_shade(22));
	knob = track_h - 4.0f;
	nk_fill_circle(canvas, nk_rect(*active ? track.x + track.w - knob - 2.0f : track.x + 2.0f, track.y + 2.0f, knob, knob),
		*active ? NK_UI_ACCENT_BRIGHT : nk_ui_shade(70));
	return changed;
}

static nk_bool nk_ui_nav_checkbox_label(struct nk_context *ctx, const char *label, nk_bool *active)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_PRESS, &r);
	nk_bool changed = nk_ui_toggle(ctx, label, active);

	if (focused && s_nav.activate)
	{
		*active = !*active;
		changed = 1;
	}
	if (focused)
		nk_ui_nav_outline(ctx, r);
	return changed;
}

static nk_bool nk_ui_nav_option_label(struct nk_context *ctx, const char *label, nk_bool active)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_PRESS, &r);
	nk_bool on = nk_option_label(ctx, label, active);

	if (focused)
		nk_ui_nav_outline(ctx, r);
	return on || (focused && s_nav.activate);
}

static nk_bool nk_ui_nav_selectable_label(struct nk_context *ctx, const char *label, nk_flags align, nk_bool *value)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_PRESS, &r);
	nk_bool changed = nk_selectable_label(ctx, label, align, value);

	if (focused && s_nav.activate)
	{
		*value = !*value;
		changed = 1;
	}
	if (focused)
		nk_ui_nav_outline(ctx, r);
	return changed;
}

static nk_bool nk_ui_nav_select_label(struct nk_context *ctx, const char *label, nk_flags align, nk_bool value)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_PRESS, &r);
	nk_bool on = nk_select_label(ctx, label, align, value);

	if (focused)
		nk_ui_nav_outline(ctx, r);
	return (focused && s_nav.activate) ? !value : on;
}

static void nk_ui_nav_property_int(struct nk_context *ctx, const char *name, int min, int *val, int max, int step, float inc_per_pixel)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_ADJUST, &r);

	if (focused && s_nav.adjust)
		*val = NK_CLAMP(min, *val + s_nav.adjust * step, max);
	nk_property_int(ctx, name, min, val, max, step, inc_per_pixel);
	if (focused)
		nk_ui_nav_outline(ctx, r);
}

static nk_bool nk_ui_nav_slider_int(struct nk_context *ctx, int min, int *val, int max, int step)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_ADJUST, &r);
	nk_bool changed = 0;

	if (focused && s_nav.adjust)
	{
		*val = NK_CLAMP(min, *val + s_nav.adjust * step, max);
		changed = 1;
	}
	changed |= nk_slider_int(ctx, min, val, max, step);
	if (focused)
		nk_ui_nav_outline(ctx, r);
	return changed;
}

static nk_flags nk_ui_nav_edit_string_zero_terminated(struct nk_context *ctx, nk_flags flags, char *buffer, int max, nk_plugin_filter filter)
{
	struct nk_rect r;
	int focused = nk_ui_nav_add(ctx, NAV_PRESS, &r);
	nk_flags result;

	if (focused && s_nav.activate)
		nk_edit_focus(ctx, flags);
	result = nk_edit_string_zero_terminated(ctx, flags, buffer, max, filter);
	if (focused)
		nk_ui_nav_outline(ctx, r);
	return result;
}

#undef nk_button_label
#undef nk_checkbox_label
#undef nk_option_label
#undef nk_property_int
#define nk_button_label nk_ui_nav_button_label
#define nk_button_symbol nk_ui_nav_button_symbol
#define nk_checkbox_label nk_ui_nav_checkbox_label
#define nk_option_label nk_ui_nav_option_label
#define nk_selectable_label nk_ui_nav_selectable_label
#define nk_select_label nk_ui_nav_select_label
#define nk_property_int nk_ui_nav_property_int
#define nk_slider_int nk_ui_nav_slider_int
#define nk_edit_string_zero_terminated nk_ui_nav_edit_string_zero_terminated

// nk_bool is `int` (or C99 `bool`) depending on toolchain -- never the same
// size as the `ubyte`/`short` fields on Netgame. Binding nk_checkbox_label
// straight to &Netgame.SomeField via a cast would let it write past the
// field into whatever's next in the struct. Always go through a same-sized
// nk_bool temporary and copy the result back explicitly instead.
// Nuklear only drags from the knob and loses the grab mid-drag; here the whole
// bar is grabbable and the value tracks the pointer directly.
static nk_bool nk_ui_slider_int(struct nk_context *ctx, int lo, int *val, int hi, int step)
{
	struct nk_input *in = &ctx->input;
	struct nk_rect bar = nk_widget_bounds(ctx);
	int before = *val, held;
	float pad, ratio;

	held = nk_input_is_mouse_down(in, NK_BUTTON_LEFT) &&
		nk_input_has_mouse_click_down_in_rect(in, NK_BUTTON_LEFT, bar, nk_true);
	nk_slider_int(ctx, lo, val, hi, step);
	if (!held || hi <= lo || step <= 0)
		return *val != before;

	pad = ctx->style.slider.padding.x;
	ratio = (in->mouse.pos.x - (bar.x + pad)) / NK_MAX(bar.w - 2.0f * pad, 1.0f);
	ratio = NK_CLAMP(0.0f, ratio, 1.0f);
	*val = lo + (int)(ratio * (hi - lo) / step + 0.5f) * step;
	*val = NK_CLAMP(lo, *val, hi);
	return *val != before;
}

static void nk_ui_checkbox_ubyte(struct nk_context *ctx, const char *label, ubyte *field)
{
	nk_bool val = *field ? nk_true : nk_false;
	nk_checkbox_label(ctx, label, &val);
	*field = val ? 1 : 0;
}

static void nk_ui_ubyte_slider_step(struct nk_context *ctx, const char *label_fmt, ubyte *field, int lo, int hi, int step)
{
	int v = *field;

	nk_labelf(ctx, NK_TEXT_LEFT, label_fmt, v);
	nk_ui_slider_int(ctx, lo, &v, hi, step);
	*field = (ubyte)v;
}

static void nk_ui_ubyte_slider(struct nk_context *ctx, const char *label_fmt, ubyte *field, int lo, int hi)
{
	nk_ui_ubyte_slider_step(ctx, label_fmt, field, lo, hi, 1);
}

static void nk_ui_checkbox_short(struct nk_context *ctx, const char *label, short *field)
{
	nk_bool val = *field ? nk_true : nk_false;
	nk_checkbox_label(ctx, label, &val);
	*field = val ? 1 : 0;
}

// ==============================
// Descent fonts: the game's own bitmap fonts, re-baked into an RGBA atlas
// and exposed to Nuklear as user fonts, so panels read as Descent menus.
// ==============================

#define NK_UI_FONT_ATLAS_WIDTH 1024
#define NK_UI_FONT_GAP 1
#define NK_UI_PALETTE_BYTES 768
#define NK_UI_FONT_CHARS 256
#define NK_UI_HEAD_PX_DIVISOR 36
#define NK_UI_REF_SCREEN_H 1080
#define NK_UI_BODY_TO_HEAD 0.6f
// Headings are drawn above their natural scale so they read as headings and
// not as another row of options.
#define NK_UI_HEAD_BOOST 1.35f
#define NK_UI_BODY_BOOST 1.85f
#define NK_UI_TITLE_TO_HEAD 1.5f
// A heading is one row; the gaps around it are sized in pixels, see
// nk_ui_column_gap_px() and NK_UI_HEAD_GAP_DIVISOR.
#define NK_UI_HEAD_ROW_ROWS 1
// Gap above a heading, as a fraction of a row.
#define NK_UI_HEAD_LEAD_DIVISOR 4
#define NK_UI_FALLBACK_GLYPH '?'
#define NK_UI_PALETTE_TO_BYTE 4
#define NK_UI_ROW_PAD_DIVISOR 4.0
#define NK_UI_HEAD_ROW_PAD_DIVISOR 4.0

struct nk_ui_glyph
{
	short x, y, w;
};

struct nk_ui_font
{
	struct nk_user_font handle;
	struct nk_ui_glyph glyph[NK_UI_FONT_CHARS];
	int first, last, src_h;
	float scale;
	int atlas_w, atlas_h;
	GLuint tex;
	int ready;
};

// Panels are set in the small Descent font the tiny menus use. Section
// headings keep the larger menu font so they still stand off the page, and
// the panel title keeps the big one.
static struct nk_ui_font s_body_font, s_head_font, s_title_font;
static grs_font *s_baked_body_src = NULL;
static int s_baked_screen_h = 0;
static int s_title_scale_max = 1;
static float nk_ui_text_width(const struct nk_ui_font *font, const char *text);
static void nk_ui_message_lines(struct nk_context *ctx, const char *text);
static void nk_ui_title_lines(struct nk_context *ctx, const char *text);

static int nk_ui_font_glyph_index(const struct nk_ui_font *font, nk_rune codepoint)
{
	if (codepoint < (nk_rune)font->first || codepoint > (nk_rune)font->last || !font->glyph[codepoint].w)
		codepoint = NK_UI_FALLBACK_GLYPH;
	if (codepoint < (nk_rune)font->first || codepoint > (nk_rune)font->last)
		return -1;
	return font->glyph[codepoint].w ? (int)codepoint : -1;
}

static float nk_ui_font_text_width(nk_handle handle, float height, const char *text, int len)
{
	const struct nk_ui_font *font = (const struct nk_ui_font *)handle.ptr;
	float width = 0.0f;
	int i, index;

	(void)height;
	for (i = 0; i < len; i++)
	{
		index = nk_ui_font_glyph_index(font, (unsigned char)text[i]);
		if (index >= 0)
			width += font->glyph[index].w * font->scale;
	}
	return width;
}

static void nk_ui_font_query_glyph(nk_handle handle, float height, struct nk_user_font_glyph *out, nk_rune codepoint, nk_rune next)
{
	const struct nk_ui_font *font = (const struct nk_ui_font *)handle.ptr;
	int index = nk_ui_font_glyph_index(font, codepoint);

	(void)height;
	(void)next;
	memset(out, 0, sizeof(*out));
	if (index < 0)
		return;

	out->width = (float)(font->glyph[index].w * font->scale);
	out->height = (float)(font->src_h * font->scale);
	out->xadvance = out->width;
	out->uv[0].x = (float)font->glyph[index].x / font->atlas_w;
	out->uv[0].y = (float)font->glyph[index].y / font->atlas_h;
	out->uv[1].x = (float)(font->glyph[index].x + font->glyph[index].w) / font->atlas_w;
	out->uv[1].y = (float)(font->glyph[index].y + font->src_h) / font->atlas_h;
}

static int nk_ui_src_glyph_width(const grs_font *src, int index)
{
	int width = (src->ft_flags & FT_PROPORTIONAL) ? src->ft_widths[index] : src->ft_w;

	return (width < 1 || width > NK_UI_FONT_ATLAS_WIDTH) ? 0 : width;
}

static const ubyte *nk_ui_src_glyph_data(const grs_font *src, int index, int width)
{
	if (src->ft_flags & FT_PROPORTIONAL)
		return src->ft_chars[index];
	if (src->ft_flags & FT_COLOR)
		return src->ft_data + index * width * src->ft_h;
	return src->ft_data + index * ((width + 7) >> 3) * src->ft_h;
}

// The game's own palette, read once. Baking from gr_palette would tint the
// menu font with whatever a custom menu background loaded there.
static const ubyte *nk_ui_font_palette(void)
{
	static ubyte palette[NK_UI_PALETTE_BYTES];
	static int loaded;

	if (!loaded)
	{
		PHYSFS_file *fp = PHYSFSX_openReadBuffered("palette.256");

		loaded = 1;
		memcpy(palette, gr_palette, sizeof(palette));
		if (fp)
		{
			PHYSFS_read(fp, palette, sizeof(palette), 1);
			PHYSFS_close(fp);
		}
	}
	return palette;
}

static void nk_ui_put_pixel(ubyte *rgba, int on, int palette_index, int colored)
{
	const ubyte *palette = nk_ui_font_palette();

	if (!on || (colored && palette_index == TRANSPARENCY_COLOR))
	{
		memset(rgba, 0, 4);
		return;
	}
	if (colored)
	{
		// Keep the font's light/dark shading but drop its yellow-orange tint:
		// Nuklear multiplies text colour by this, so a neutral glyph lets the
		// theme (and hover state) pick the colour.
		int brightest = max(palette[palette_index * 3], max(palette[palette_index * 3 + 1], palette[palette_index * 3 + 2]));
		memset(rgba, min(255, brightest * NK_UI_PALETTE_TO_BYTE), 3);
	}
	else
		memset(rgba, 255, 3);
	rgba[3] = 255;
}

static void nk_ui_blit_glyph(ubyte *atlas, int atlas_w, const struct nk_ui_glyph *slot, const grs_font *src, const ubyte *data, int colored)
{
	int row, col, bits = 0, mask = 0;

	for (row = 0; row < src->ft_h; row++)
	{
		mask = 0;
		for (col = 0; col < slot->w; col++)
		{
			ubyte *pixel = atlas + ((slot->y + row) * atlas_w + slot->x + col) * 4;

			if (colored)
				nk_ui_put_pixel(pixel, 1, *data++, 1);
			else
			{
				if (!mask)
				{
					bits = *data++;
					mask = 0x80;
				}
				nk_ui_put_pixel(pixel, bits & mask, 0, 0);
				mask >>= 1;
			}
		}
	}
}

// Lays glyphs out row by row; returns the atlas height needed.
static int nk_ui_layout_glyphs(struct nk_ui_font *font, const grs_font *src)
{
	int x = 0, y = 0, i, width;

	for (i = src->ft_minchar; i <= src->ft_maxchar; i++)
	{
		width = nk_ui_src_glyph_width(src, i - src->ft_minchar);
		if (!width)
			continue;
		if (x + width + NK_UI_FONT_GAP > NK_UI_FONT_ATLAS_WIDTH)
		{
			x = 0;
			y += src->ft_h + NK_UI_FONT_GAP;
		}
		font->glyph[i].x = (short)x;
		font->glyph[i].y = (short)y;
		font->glyph[i].w = (short)width;
		x += width + NK_UI_FONT_GAP;
	}
	return y + src->ft_h + NK_UI_FONT_GAP;
}

static int nk_ui_bake_font(struct nk_ui_font *font, const grs_font *src, int scale)
{
	ubyte *atlas;
	int i, colored = (src->ft_flags & FT_COLOR) != 0;

	memset(font->glyph, 0, sizeof(font->glyph));
	font->first = src->ft_minchar;
	font->last = src->ft_maxchar;
	font->src_h = src->ft_h;
	font->scale = scale;
	font->atlas_w = NK_UI_FONT_ATLAS_WIDTH;
	font->atlas_h = nk_ui_layout_glyphs(font, src);

	atlas = (ubyte *)d_calloc(font->atlas_w * font->atlas_h, 4);
	if (!atlas)
		return 0;

	for (i = src->ft_minchar; i <= src->ft_maxchar; i++)
	{
		int width = font->glyph[i].w;
		if (width)
			nk_ui_blit_glyph(atlas, font->atlas_w, &font->glyph[i], src, nk_ui_src_glyph_data(src, i - src->ft_minchar, width), colored);
	}

	if (font->tex)
		glDeleteTextures(1, &font->tex);
	glGenTextures(1, &font->tex);
	glBindTexture(GL_TEXTURE_2D, font->tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, font->atlas_w, font->atlas_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas);
	glBindTexture(GL_TEXTURE_2D, 0);
	d_free(atlas);

	font->handle.userdata = nk_handle_ptr(font);
	font->handle.height = (float)(src->ft_h * scale);
	font->handle.width = nk_ui_font_text_width;
	font->handle.query = nk_ui_font_query_glyph;
	font->handle.texture = nk_handle_id((int)font->tex);
	font->ready = 1;
	return 1;
}

#define NK_UI_MAX_SCREEN_FRAC 0.95f
#define NK_UI_MAX_LAYOUT_ASPECT (16.0f / 9.0f)
#define NK_UI_MODAL_FPS 60

// Panels size themselves as a share of the screen. On an ultrawide that share
// of the full width is a stretched slab, so they size against a 16:9 slice
// instead and stay centred; a narrower screen is used as it is.
#define UI_WIDE_MIN	100
#define UI_WIDE_MAX	240	// 16:9 x 2.4 covers 32:9 super-ultrawides

static int nk_ui_layout_width(int width, int height)
{
	int wide_pct = max(UI_WIDE_MIN, min(GameCfg.UiWideLayout, UI_WIDE_MAX));
	int widest = (int)(height * NK_UI_MAX_LAYOUT_ASPECT * wide_pct / 100.0f);

	return width < widest ? width : widest;
}
#define NK_UI_MODAL_MIN_WIDTH_ROWS 24
#define NK_UI_NUMBER_EXTRA_ROWS 5
#define NK_UI_INPUT_MIN_CHARS 24
#define NK_UI_SCROLLBAR_ROWS 1

// Pixel width of the widest line in `text` (a table row counts each tab cell
// separately) when drawn in `font`.
static float nk_ui_text_width(const struct nk_ui_font *font, const char *text)
{
	float widest = 0.0f, line = 0.0f;
	const char *c;

	for (c = text; ; c++)
	{
		if (*c == '\n' || *c == '\t' || !*c)
		{
			widest = line > widest ? line : widest;
			line = 0.0f;
			if (!*c)
				break;
			continue;
		}
		line += nk_ui_font_text_width(nk_handle_ptr((void *)font), 0.0f, c, 1);
	}
	return widest;
}

static float s_widest_label = 0.0f;

static void nk_ui_note(const char *text, float extra_rows)
{
	float wanted;

	if (!text || !s_body_font.ready)
		return;
	wanted = nk_ui_text_width(&s_body_font, text) + extra_rows * s_row_h;
	if (wanted > s_widest_label)
		s_widest_label = wanted;
}

// SNG: a row of toggles asks for room for all its columns, then drops to
// fewer when the panel still can't fit them, instead of clipping labels
static void nk_ui_toggle_row(struct nk_context *ctx, int wanted, const char *const *labels, int count)
{
	float avail = nk_window_get_content_region(ctx).w;
	float gap = ctx->style.window.spacing.x;
	float need = 0.0f;
	int cols = wanted;
	int i;

	for (i = 0; i < count; i++)
		if (s_body_font.ready)
			need = max(need, nk_ui_text_width(&s_body_font, labels[i]) + NK_UI_TOGGLE_EXTRA_ROWS * s_row_h);
	if (need * wanted + gap * (wanted - 1) > s_widest_label)
		s_widest_label = need * wanted + gap * (wanted - 1);
	while (cols > 1 && need * cols + gap * (cols - 1) > avail)
		cols--;
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, cols);
}

// Widest a single item wants its panel to be, widget chrome included.
static int nk_ui_is_section_head(const newmenu_item *item);

// The font this panel's items are drawn in: the heading font on a menu that
// is only a list of places to go, the small one everywhere else. Measuring
// and drawing have to agree, so both read it here.
static const struct nk_ui_font *s_item_font = &s_body_font;

static float nk_ui_item_width(const newmenu_item *item)
{
	const struct nk_ui_font *font = (s_head_font.ready && nk_ui_is_section_head(item)) ? &s_head_font : s_item_font;
	float text = item->text ? nk_ui_text_width(font, item->text) : 0.0f;
	float box = (float)s_row_h;

	switch (item->type)
	{
		case NM_TYPE_CHECK:
		case NM_TYPE_RADIO:
			return text + box * 2;
		case NM_TYPE_NUMBER:
			return text + box * NK_UI_NUMBER_EXTRA_ROWS;
		case NM_TYPE_INPUT:
		case NM_TYPE_INPUT_MENU:
			return nk_ui_font_text_width(nk_handle_ptr(&s_body_font), 0.0f, "0", 1) * min(item->text_len, NK_UI_INPUT_MIN_CHARS) + box;
		case NM_TYPE_MENU:
			if (item->text && strchr(item->text, '\t'))
				return 0.0f;
			return text + box;
		default:
			if (item->text && strchr(item->text, '\t'))
				return 0.0f;
			return text;
	}
}

#define NK_UI_WHITE_TEX_SIZE 2
static GLuint s_white_tex = 0;

// Untextured shapes (panels, buttons) sample this; unlike the stock atlas it
// is rebuilt with the fonts, so it survives the GL context a mode switch makes.
static void nk_ui_bake_white_texture(void)
{
	ubyte white[NK_UI_WHITE_TEX_SIZE * NK_UI_WHITE_TEX_SIZE * 4];

	memset(white, 255, sizeof(white));
	if (s_white_tex)
		glDeleteTextures(1, &s_white_tex);
	glGenTextures(1, &s_white_tex);
	glBindTexture(GL_TEXTURE_2D, s_white_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, NK_UI_WHITE_TEX_SIZE, NK_UI_WHITE_TEX_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
	glBindTexture(GL_TEXTURE_2D, 0);
	s_device.tex_null.texture = nk_handle_id((int)s_white_tex);
	s_device.tex_null.uv = nk_vec2(0.5f, 0.5f);
}

static void nk_ui_apply_theme(struct nk_context *ctx)
{
	// Deep steel-blue panels with cool blue trim; one accent family so the
	// whole scheme retunes from the four ACCENT values.
	struct nk_color table[NK_COLOR_COUNT];
	struct nk_color accent = NK_UI_ACCENT;
	struct nk_color bright = NK_UI_ACCENT_BRIGHT;
	struct nk_color title = NK_UI_TITLE_TEXT;
	int pad = max(6, s_row_h / 3);

	table[NK_COLOR_TEXT] = nk_rgba(222, 228, 238, 255);
	table[NK_COLOR_WINDOW] = nk_ui_shade(0);
	table[NK_COLOR_HEADER] = nk_ui_shade(14);
	table[NK_COLOR_BORDER] = NK_UI_ACCENT_DIM;
	table[NK_COLOR_BUTTON] = nk_ui_shade(20);
	table[NK_COLOR_BUTTON_HOVER] = nk_ui_shade(42);
	table[NK_COLOR_BUTTON_ACTIVE] = NK_UI_ACCENT_DIM;
	table[NK_COLOR_TOGGLE] = nk_ui_shade(10);
	table[NK_COLOR_TOGGLE_HOVER] = nk_ui_shade(30);
	table[NK_COLOR_TOGGLE_CURSOR] = accent;
	table[NK_COLOR_SELECT] = nk_ui_shade(12);
	table[NK_COLOR_SELECT_ACTIVE] = NK_UI_ACCENT_DIM;
	table[NK_COLOR_SLIDER] = nk_ui_shade(28);	// must show on a card (shade 10)
	table[NK_COLOR_SLIDER_CURSOR] = accent;
	table[NK_COLOR_SLIDER_CURSOR_HOVER] = bright;
	table[NK_COLOR_SLIDER_CURSOR_ACTIVE] = bright;
	table[NK_COLOR_PROPERTY] = nk_ui_shade(16);
	table[NK_COLOR_EDIT] = nk_rgba(8, 10, 15, 255);
	table[NK_COLOR_EDIT_CURSOR] = bright;
	table[NK_COLOR_COMBO] = nk_ui_shade(16);
	table[NK_COLOR_CHART] = nk_ui_shade(12);
	table[NK_COLOR_CHART_COLOR] = accent;
	table[NK_COLOR_CHART_COLOR_HIGHLIGHT] = nk_rgba(255, 60, 40, 255);
	table[NK_COLOR_SCROLLBAR] = nk_ui_shade(6);
	table[NK_COLOR_SCROLLBAR_CURSOR] = nk_ui_shade(56);
	table[NK_COLOR_SCROLLBAR_CURSOR_HOVER] = nk_ui_shade(84);
	table[NK_COLOR_SCROLLBAR_CURSOR_ACTIVE] = accent;
	table[NK_COLOR_TAB_HEADER] = nk_ui_shade(14);
	nk_style_from_table(ctx, table);

	ctx->style.window.border = 1.0f;
	ctx->style.window.rounding = NK_UI_ROUNDING;
	ctx->style.window.scrollbar_size = nk_vec2((float)max(6, s_row_h / 3), (float)max(6, s_row_h / 3));
	ctx->style.window.padding = nk_vec2((float)pad, (float)pad);
	ctx->style.window.spacing = nk_vec2((float)pad, (float)(pad / 3));
	ctx->style.window.header.padding = nk_vec2((float)pad, (float)(pad / 2));
	ctx->style.window.header.label_padding = nk_vec2((float)pad, (float)(pad / 2));
	ctx->style.window.header.label_normal = title;
	ctx->style.window.header.label_hover = title;
	ctx->style.window.header.label_active = title;
	ctx->style.button.rounding = NK_UI_ROUNDING;
	ctx->style.button.border = 1.0f;
	ctx->style.button.border_color = nk_ui_shade(58);
	ctx->style.button.padding = nk_vec2((float)pad, (float)(pad / 2));
	ctx->style.button.text_hover = bright;
	ctx->style.button.text_active = nk_rgba(255, 255, 255, 255);
	ctx->style.slider.rounding = NK_UI_ROUNDING;
	ctx->style.slider.bar_height = (float)max(3, s_row_h / 6);
	ctx->style.slider.cursor_size = nk_vec2((float)max(10, s_row_h / 2), (float)max(10, s_row_h / 2));
	// Nuklear centres the knob on the bar end, so half of it hangs outside.
	ctx->style.slider.padding = nk_vec2(ctx->style.slider.cursor_size.x * 0.5f + 1.0f, 2.0f);
	ctx->style.edit.rounding = NK_UI_ROUNDING;
	ctx->style.edit.border = 1.0f;
	ctx->style.edit.border_color = nk_ui_shade(58);
	// Nuklear highlights selected text in the plain text colour, which over
	// a dark field reads as a white bar covering the value.
	ctx->style.edit.selected_normal = NK_UI_ACCENT_DIM;
	ctx->style.edit.selected_hover = NK_UI_ACCENT_DIM;
	ctx->style.edit.selected_text_normal = table[NK_COLOR_TEXT];
	ctx->style.edit.selected_text_hover = table[NK_COLOR_TEXT];
	ctx->style.edit.cursor_size = 2.0f;
	ctx->style.property.rounding = 0.0f;
	ctx->style.scrollv.rounding = NK_UI_ROUNDING;
	ctx->style.scrollv.rounding_cursor = NK_UI_ROUNDING;
	ctx->style.selectable.rounding = NK_UI_ROUNDING;
	ctx->style.selectable.text_hover = bright;
	ctx->style.selectable.text_normal_active = nk_rgba(255, 255, 255, 255);
	ctx->style.combo.rounding = NK_UI_ROUNDING;
	ctx->style.combo.border = 1.0f;
	ctx->style.combo.border_color = nk_ui_shade(58);
	ctx->style.combo.label_hover = bright;
	ctx->style.contextual_button.rounding = 0.0f;
	ctx->style.contextual_button.text_hover = bright;
	// Tree tabs are the section headings of the immediate-mode screens, so
	// they are drawn the way newmenu draws its headings.
	ctx->style.tab.background = nk_style_item_color(nk_ui_shade(8));
	ctx->style.tab.border_color = NK_UI_ACCENT_DIM;
	ctx->style.tab.text = bright;
	ctx->style.tab.border = 0.0f;
	ctx->style.tab.rounding = 0.0f;
	ctx->style.tab.sym_minimize = NK_SYMBOL_PLUS;
	ctx->style.tab.sym_maximize = NK_SYMBOL_MINUS;
	ctx->style.tab.tab_minimize_button.text_normal = bright;
	ctx->style.tab.tab_minimize_button.text_hover = bright;
	ctx->style.tab.tab_minimize_button.text_active = bright;
	ctx->style.tab.tab_maximize_button = ctx->style.tab.tab_minimize_button;
}

int nk_ui_menu_color_count(void)
{
	return NK_UI_MENU_COLOR_COUNT;
}

const char *nk_ui_menu_color_name(int index)
{
	if (index < 0 || index >= NK_UI_MENU_COLOR_COUNT)
		index = 0;
	return s_menu_colors[index].name;
}

void nk_ui_set_menu_color(int index)
{
	if (index < 0 || index >= NK_UI_MENU_COLOR_COUNT)
		index = 0;
	if (index == s_menu_color)
		return;
	s_menu_color = index;
	if (s_initialized)
		nk_ui_apply_theme(s_ctx);
}

// Everything a panel spends outside its rows: title bar, window padding and
// border, plus a row of slack so the last row is never clipped.
static int nk_ui_panel_chrome_height(void)
{
	const struct nk_style_window *win = &s_ctx->style.window;
	float title = s_title_font.ready ? s_title_font.handle.height : (float)s_row_h;
	float header = title + (win->header.padding.y + win->header.label_padding.y) * 2;

	return (int)(header + win->padding.y * 2 + win->border * 2 + s_row_h + win->spacing.y);
}

// Re-bakes the Descent fonts when the game swapped them, when the screen
// size changed, or when the GL context was thrown away underneath us, and
// rederives every metric from the result. Call before building a frame.
static void nk_ui_forget_textures(void);

// The GL context is rebuilt by video mode changes, and the game then hands
// our old texture ids to its own textures -- so glIsTexture() stays true
// while the id draws someone else's picture. Compare generations instead,
// and drop the ids without deleting them: they are no longer ours.
static void nk_ui_sync_context(void)
{
	static int seen = -1;

	if (seen == ogl_context_generation)
		return;
	if (seen >= 0)
		nk_ui_forget_textures();
	seen = ogl_context_generation;
}

static const int Scale_presets[] = { 75, 100, 150, 200 };	// GUI 1..4
#define NUM_SCALE_PRESETS ((int)(sizeof(Scale_presets) / sizeof(Scale_presets[0])))

int nk_ui_scale_preset_count(void)
{
	return NUM_SCALE_PRESETS;
}

int nk_ui_scale_preset(int index)
{
	return Scale_presets[max(0, min(index, NUM_SCALE_PRESETS - 1))];
}

int nk_ui_scale_nearest_preset(int percent)
{
	int i, best = 0;

	for (i = 1; i < NUM_SCALE_PRESETS; i++)
		if (abs(Scale_presets[i] - percent) < abs(Scale_presets[best] - percent))
			best = i;
	return best;
}

#define UI_TEXT_MIN	70
#define UI_TEXT_MAX	150
#define UI_ROWS_MIN	50
#define UI_ROWS_MAX	200
#define UI_WIDTH_MIN	70
#define UI_WIDTH_MAX	150
#define UI_STOCK	100

static int clamp_pct(int value, int lo, int hi)
{
	return max(lo, min(value, hi));
}

static float nk_ui_text_factor(void)
{
	return clamp_pct(GameCfg.UiTextScale, UI_TEXT_MIN, UI_TEXT_MAX) / 100.0f;
}

static float nk_ui_row_factor(void)
{
	return clamp_pct(GameCfg.UiRowSpacing, UI_ROWS_MIN, UI_ROWS_MAX) / 100.0f;
}

static float nk_ui_width_factor(void)
{
	return clamp_pct(GameCfg.UiPanelWidth, UI_WIDTH_MIN, UI_WIDTH_MAX) / 100.0f;
}

static int nk_ui_scale_percent(void)
{
	return max(NK_UI_SCALE_MIN, min(GameCfg.UiScale, NK_UI_SCALE_MAX));
}

// Shrink applied on top of the player's scale so the front menu fits the
// screen without scrolling. Lists (tables) never use it: they scroll.
#define NK_UI_FIT_MIN		0.4f
#define NK_UI_FIT_SLACK		1.1f	// room needed before growing back, so it can't flicker
static float s_fit_scale = 1.0f;

static float nk_ui_scale(void)
{
	return nk_ui_scale_percent() / 100.0f * s_fit_scale;
}

static int nk_ui_scale_key(void)
{
	return (int)(nk_ui_scale() * 1000.0f + 0.5f) * 1000000 +
		clamp_pct(GameCfg.UiTextScale, UI_TEXT_MIN, UI_TEXT_MAX) * 1000 +
		clamp_pct(GameCfg.UiRowSpacing, UI_ROWS_MIN, UI_ROWS_MAX);
}

static int s_baked_scale = 0;

static void nk_ui_sync_fonts(void)
{
	grs_font *body = GAME_FONT, *head = MEDIUM1_FONT, *title = HUGE_FONT;
	int screen_h = grd_curscreen->sc_h;
	int head_px, head_scale, base_h, head_h, body_h, body_scale, title_scale;
	float stretch, base_px, body_px;
	int textures_lost;

	if (!s_initialized || !body)
		return;

	// SDL 1.2 builds a new GL context for every video mode change, which
	// silently invalidates every texture id we hold. Sampling one of those
	// draws solid white, so the text becomes blocks; ask GL rather than try
	// to guess which game events rebuild the context.
	nk_ui_sync_context();
	textures_lost = s_body_font.ready && !glIsTexture(s_body_font.tex);

	if (s_body_font.ready && !textures_lost && body == s_baked_body_src && screen_h == s_baked_screen_h &&
		s_baked_scale == nk_ui_scale_key())
		return;

	// Re-baking frees the font textures, and a panel already built into the
	// pending frame still points at them -- its text would then be drawn
	// with whatever GL hands out next, as solid blocks. Present that frame
	// before replacing anything it refers to.
	nk_ui_flush();

	// Sizes hang off the heading font, which is what the panels used to be
	// set in: the body is a fraction of it and the title a multiple, so the
	// whole scheme keeps its proportions at any resolution.
	// SNG: sizes are worked out at a reference height with whole-number
	// font steps, then stretched smoothly to this screen, so text keeps the
	// same share of every panel at any resolution (no step that overflows
	// fixed rows on some heights and not others)
	head_px = max(head->ft_h, NK_UI_REF_SCREEN_H / NK_UI_HEAD_PX_DIVISOR);
	head_scale = max(1, (head_px + head->ft_h / 2) / head->ft_h);
	base_h = head->ft_h * head_scale;
	body_scale = max(1, (int)(base_h * NK_UI_BODY_TO_HEAD / body->ft_h + 0.5f));
	// A body no smaller than the heading over it is not a body.
	while (body_scale > 1 && body->ft_h * body_scale >= base_h)
		body_scale--;
	stretch = (float)screen_h / NK_UI_REF_SCREEN_H;
	base_px = max((float)head->ft_h, base_h * stretch);
	body_px = max((float)body->ft_h, body->ft_h * body_scale * stretch);

	// The boost is fractional, so the atlas stays at 1x and only the draw
	// size grows; the body still sizes off the unboosted height.
	head_h = (int)(base_px * NK_UI_HEAD_BOOST * nk_ui_scale() * nk_ui_text_factor() + 0.5f);
	if (!nk_ui_bake_font(&s_body_font, body, 1))
		return;
	body_h = (int)(body_px * NK_UI_BODY_BOOST * nk_ui_scale() * nk_ui_text_factor() + 0.5f);
	s_body_font.scale = (float)body_h / body->ft_h;
	s_body_font.handle.height = (float)body_h;
	nk_ui_bake_white_texture();

	if (head && nk_ui_bake_font(&s_head_font, head, 1))
	{
		s_head_font.scale = (float)head_h / head->ft_h;
		s_head_font.handle.height = (float)head_h;
	}

	if (title && nk_ui_bake_font(&s_title_font, title, 1))
	{
		title_scale = max(1, (int)(head_h * NK_UI_TITLE_TO_HEAD / title->ft_h + 0.5f));
		s_title_scale_max = title_scale;
		s_title_font.scale = title_scale;
		s_title_font.handle.height = (float)(title->ft_h * title_scale);
	}

	s_baked_body_src = body;
	s_baked_screen_h = screen_h;
	s_baked_scale = nk_ui_scale_key();
	// Rows must clear the heading font too: headings and navigation menus
	// are drawn in it, at the same row height as everything else.
	s_row_h = body_h + (int)(body_h / NK_UI_ROW_PAD_DIVISOR * nk_ui_row_factor());
	s_row_h = max(s_row_h, head_h + (int)(head_h / NK_UI_HEAD_ROW_PAD_DIVISOR * nk_ui_row_factor()));
	nk_style_set_font(s_ctx, &s_body_font.handle);
	nk_ui_apply_theme(s_ctx);
	s_chrome_h = nk_ui_panel_chrome_height();
}

static void nk_ui_init_once(void)
{
	const void *image;
	int w, h;

	if (s_initialized)
		return;

	s_ctx = &s_ctx_storage;
	nk_init_default(s_ctx, 0);
	nk_buffer_init_default(&s_device.cmds);

	nk_font_atlas_init_default(&s_atlas);
	nk_font_atlas_begin(&s_atlas);
	image = nk_font_atlas_bake(&s_atlas, &w, &h, NK_FONT_ATLAS_RGBA32);
	nk_ui_upload_atlas(image, w, h);
	nk_font_atlas_end(&s_atlas, nk_handle_id((int)s_device.font_tex), &s_device.tex_null);
	if (s_atlas.default_font)
		nk_style_set_font(s_ctx, &s_atlas.default_font->handle);

	s_menu_color = (GameCfg.MenuColor >= 0 && GameCfg.MenuColor < NK_UI_MENU_COLOR_COUNT) ? GameCfg.MenuColor : 0;
	nk_ui_apply_theme(s_ctx);

	s_initialized = 1;
	nk_ui_sync_fonts();
}

// One iteration of a modal Nuklear screen: pump input, let the caller build
// widgets into a floating window sized to the current draw area, then
// render+present. Returns 0 if the player closed the window/quit, 1
// otherwise. `size_frac` is the window's (width, height) as a fraction of
// the screen -- smaller screens (like the object/weapon toggle lists) should
// pass a smaller fraction so they read as a floating panel, not a takeover.
// The title bar is drawn during nk_begin, so swap in the big Descent title
// font just for that call.
static void nk_ui_set_title_scale(int scale)
{
	s_title_font.scale = scale;
	s_title_font.handle.height = (float)(s_title_font.src_h * scale);
}

// Largest title scale (down to 1) at which `title` fits `avail` pixels, or 0.
static int nk_ui_fit_title_scale(const char *title, float avail)
{
	int scale;

	for (scale = s_title_scale_max; scale >= 1; scale--)
	{
		nk_ui_set_title_scale(scale);
		if (nk_ui_text_width(&s_title_font, title) <= avail)
			return scale;
	}
	return 0;
}

// The big Descent font is very wide, so a long title steps down in size and
// finally falls back to the body font rather than running off the panel.
// SNG: a panel whose content overflowed last frame keeps a footer row, so
// the scroll hint and the size grip sit under the scrollbar, not on items
#define NK_UI_FOOTER_SLOTS	8
#define NK_UI_MORE_SLACK	2.0f
static struct nk_window *s_footer_wins[NK_UI_FOOTER_SLOTS];
static int s_footer_next;

static int nk_ui_footer_slot(const struct nk_window *win)
{
	int i;

	for (i = 0; win && i < NK_UI_FOOTER_SLOTS; i++)
		if (s_footer_wins[i] == win)
			return i;
	return -1;
}

static int nk_ui_has_footer(struct nk_context *ctx)
{
	struct nk_panel *layout = ctx->current->layout;

	return nk_ui_footer_slot(ctx->current) >= 0 && layout->footer_height >= s_row_h;
}

// judged against the view as it would be without the footer, so it can't flicker
static void nk_ui_note_overflow(struct nk_context *ctx)
{
	struct nk_panel *layout = ctx->current->layout;
	float view_bottom = layout->bounds.y + layout->bounds.h + (nk_ui_has_footer(ctx) ? layout->footer_height : 0.0f);
	int overflows = layout->at_y + layout->row.height > view_bottom + NK_UI_MORE_SLACK;
	int slot = nk_ui_footer_slot(ctx->current);

	if (overflows && slot < 0)
	{
		s_footer_wins[s_footer_next] = ctx->current;
		s_footer_next = (s_footer_next + 1) % NK_UI_FOOTER_SLOTS;
	}
	else if (!overflows && slot >= 0)
		s_footer_wins[slot] = NULL;
}

static int nk_ui_begin_panel(const char *name, const char *title, struct nk_rect bounds, nk_flags flags)
{
	float footer_h = s_ctx->style.window.scrollbar_size.y;
	float avail = bounds.w - (s_ctx->style.window.header.padding.x
		+ s_ctx->style.window.header.label_padding.x) * 2 - s_ctx->style.window.border * 2;
	int fit = s_title_font.ready ? nk_ui_fit_title_scale(title, avail) : 0;
	// Too long even for the smallest big-font step: fall back to the heading
	// font, never to the small font the panel body is set in.
	const struct nk_ui_font *font = fit ? &s_title_font : (s_head_font.ready ? &s_head_font : NULL);
	int opened;

	if (font)
		nk_style_push_font(s_ctx, &font->handle);
	if (!(flags & NK_WINDOW_NO_SCROLLBAR) && nk_ui_footer_slot(nk_window_find(s_ctx, name)) >= 0)
		s_ctx->style.window.scrollbar_size.y = (float)s_row_h;	// nuklear sizes the footer from this
	opened = nk_begin_titled(s_ctx, name, title, bounds, flags);
	s_ctx->style.window.scrollbar_size.y = footer_h;
	if (font)
		nk_style_pop_font(s_ctx);
	if (s_title_font.ready)
		nk_ui_set_title_scale(s_title_scale_max);
	return opened;
}

// Nested screens can't run inside a build callback: their render ends in
// nk_clear(), which frees the calling window mid-layout. Callbacks queue
// the screen here and nk_ui_frame() runs it once its own frame is done.
static void (*s_pending_screen)(void) = NULL;

static void nk_ui_defer(void (*screen)(void))
{
	s_pending_screen = screen;
}

static void nk_ui_run_pending_screen(void)
{
	void (*screen)(void) = s_pending_screen;

	s_pending_screen = NULL;
	if (screen)
		screen();
}

// Keys and wheel steps gathered this frame, in whole rows. `before` is the
// scroll offset when the panel opened, used to tell whether Nuklear moved it.
static void nk_ui_apply_manual_scroll(nk_uint scroll_x, nk_uint before, int use_arrows)
{
	nk_uint after = before;
	int delta = use_arrows ? s_arrow_steps * NK_UI_ROW_HEIGHT : 0;

	nk_window_get_scroll(s_ctx, &scroll_x, &after);
	if (after == before)
		delta += s_wheel_steps * NK_UI_SCROLL_ROWS_PER_STEP * NK_UI_ROW_HEIGHT;
	s_wheel_steps = 0;
	if (use_arrows)
		s_arrow_steps = 0;
	if (!delta)
		return;

	delta += (int)after;
	nk_window_set_scroll(s_ctx, scroll_x, (nk_uint)(delta < 0 ? 0 : delta));
}

// True once per Enter press; screens treat it as their default action.
static int nk_ui_take_enter(void)
{
	int pressed = s_enter_pressed;

	s_enter_pressed = 0;
	return pressed;
}

static float s_modal_need = 0.0f;

// Corner grip: drag a panel's bottom-right corner to resize the whole UI.
// The new size is saved when the button comes up.
static int s_grip_dragging;
static int s_grip_start_scale;
static float s_grip_start_reach;

static float nk_ui_reach(const struct nk_input *in, struct nk_rect panel)
{
	float dx = in->mouse.pos.x - (panel.x + panel.w * 0.5f);
	float dy = in->mouse.pos.y - (panel.y + panel.h * 0.5f);

	return NK_MAX((float)sqrt(dx * dx + dy * dy), 1.0f);
}

static void nk_ui_draw_grip(struct nk_context *ctx, struct nk_rect grip)
{
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_color color = s_grip_dragging ? NK_UI_ACCENT : NK_UI_ACCENT_DIM;

	nk_push_scissor(canvas, nk_rect(-8192.0f, -8192.0f, 16384.0f, 16384.0f));
	nk_fill_triangle(canvas, grip.x + grip.w, grip.y, grip.x + grip.w, grip.y + grip.h,
		grip.x, grip.y + grip.h, color);
}

static void nk_ui_scale_grip(struct nk_context *ctx)
{
	struct nk_input *in = &ctx->input;
	struct nk_rect panel = nk_window_get_bounds(ctx);
	float size = (float)s_row_h * 0.75f;
	struct nk_rect grip = nk_rect(panel.x + panel.w - size, panel.y + panel.h - size, size, size);
	int percent;

	if (!s_grip_dragging && nk_input_is_mouse_down(in, NK_BUTTON_LEFT) &&
		nk_input_has_mouse_click_down_in_rect(in, NK_BUTTON_LEFT, grip, nk_true))
	{
		s_grip_dragging = 1;
		s_grip_start_scale = nk_ui_scale_percent();
		s_grip_start_reach = nk_ui_reach(in, panel);
	}
	if (s_grip_dragging && !nk_input_is_mouse_down(in, NK_BUTTON_LEFT))
	{
		s_grip_dragging = 0;
		WriteConfigFile();
	}
	if (s_grip_dragging)
	{
		percent = (int)(s_grip_start_scale * nk_ui_reach(in, panel) / s_grip_start_reach + 0.5f);
		percent = max(NK_UI_SCALE_MIN, min(percent, NK_UI_SCALE_MAX));
		if (abs(percent - GameCfg.UiScale) >= 2)
			GameCfg.UiScale = percent;
		// the window must not move while its corner is the handle
		in->mouse.buttons[NK_BUTTON_LEFT].clicked_pos = in->mouse.pos;
	}
	nk_ui_draw_grip(ctx, grip);
}

static int nk_ui_frame(const char *title, struct nk_vec2 size_frac, void (*build)(struct nk_context *ctx, void *userdata), void *userdata)
{
	SDL_Event evt;
	int width = grd_curscreen->sc_w, height = grd_curscreen->sc_h;
	int layout_w = nk_ui_layout_width(grd_curscreen->sc_w, grd_curscreen->sc_h);
	struct nk_rect bounds;
	float panel_w, panel_h;
	int title_wraps;
	nk_flags win_flags = NK_WINDOW_BORDER | NK_WINDOW_MOVABLE | NK_WINDOW_TITLE | NK_WINDOW_SCROLL_AUTO_HIDE;

	// This loop bypasses event_process(); the join retry and timeout read the clock.
	timer_update();
	s_fit_scale = 1.0f;		// full screens scroll their own panes; only menus shrink to fit
	nk_ui_sync_fonts();
	mouse_cursor_autohide();

	// Only keys pressed while this screen is up may act on it: the Enter
	// that chose "HOST GAME" in the menu underneath is still flagged when
	// we get here, and would otherwise start the game immediately.
	s_enter_pressed = 0;
	s_escape_pressed = 0;

	nk_input_begin(s_ctx);
	while (SDL_PollEvent(&evt))
	{
		if (evt.type == SDL_QUIT)
		{
			nk_input_end(s_ctx);
			return 0;
		}
		if (!GameArg.CtlNoJoystick && !event_pad_as_key(&evt))
			continue;
		nk_ui_handle_event(&evt);
	}
	if (!GameArg.CtlNoJoystick && event_pad_repeat(&evt))
		nk_ui_handle_event(&evt);
	nk_input_end(s_ctx);

	if (s_escape_pressed)
	{
		s_escape_pressed = 0;
		return 0;
	}

	nk_ui_draw_underlying_windows();

	panel_w = max(layout_w * size_frac.x * nk_ui_scale() * nk_ui_width_factor(), (float)(s_row_h * NK_UI_MODAL_MIN_WIDTH_ROWS));
	panel_w = max(panel_w, s_modal_need + s_ctx->style.window.padding.x * 2 + s_ctx->style.window.border * 2 + s_row_h * NK_UI_SCROLLBAR_ROWS);
	if (s_title_font.ready)
		panel_w = max(panel_w, nk_ui_text_width(&s_title_font, title) / s_title_font.scale + s_ctx->style.window.padding.x * 4);
	panel_w = min(panel_w, layout_w * NK_UI_MAX_SCREEN_FRAC);
	title_wraps = nk_ui_text_width(s_head_font.ready ? &s_head_font : &s_body_font, title)
		> panel_w - s_ctx->style.window.padding.x * 2 - s_row_h * NK_UI_SCROLLBAR_ROWS;
	if (title_wraps)
		win_flags &= ~NK_WINDOW_TITLE;
	panel_h = min(height * size_frac.y * nk_ui_scale(), height * NK_UI_MAX_SCREEN_FRAC);
	bounds = nk_rect((width - panel_w) * 0.5f, (height - panel_h) * 0.5f, panel_w, panel_h);
	nk_ui_claim_panel(title);
	if (nk_ui_begin_panel(title, title_wraps ? "" : title, bounds, win_flags))
	{
		nk_uint scroll_x = 0, scroll_y_before = 0;

		nk_window_get_scroll(s_ctx, &scroll_x, &scroll_y_before);
		if (title_wraps)
		{
			nk_layout_row_dynamic(s_ctx, (float)NK_UI_ROW_HEIGHT, 1);
			nk_ui_title_lines(s_ctx, title);
		}
		s_widest_label = 0.0f;
		nk_ui_nav_begin((const void *)build);
		s_nav.collecting = 1;
		build(s_ctx, userdata);
		s_nav.collecting = 0;
		nk_ui_nav_end();
		s_modal_need = s_widest_label;
		nk_ui_more_below(s_ctx);
		nk_ui_apply_manual_scroll(scroll_x, scroll_y_before, 1);
		nk_ui_scale_grip(s_ctx);
	}
	nk_end(s_ctx);
	nk_window_set_focus(s_ctx, title);
	s_dim_next = 1;
	s_wheel_steps = 0;
	s_arrow_steps = 0;
	s_enter_pressed = 0;

	s_panels_pending = 1;
	nk_ui_flush();
	ogl_swap_buffers_internal();
	timer_delay2(NK_UI_MODAL_FPS);	// uncapped, a big screen redraws thousands of times a second
	nk_ui_run_pending_screen();

	return 1;
}

// ==============================
// Objects allowed / spawn-with / static-weapons -- same design as the rest
// of the Nuklear UI, replacing the old newmenu-based popups these used to
// delegate to (net_udp_set_power / net_udp_spawn_with_weapons_menu /
// net_udp_staticpowerupsmenu, still used by the legacy non-OGL fallback).
// ==============================

static void nk_ui_build_objects_allowed(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;
	int i;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (nk_ui_take_enter())
		*running = 0;
	if (nk_button_label(ctx, "Back"))
		*running = 0;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	for (i = 0; i < MULTI_ALLOW_POWERUP_MAX; i++)
	{
		ubyte bit = (Netgame.AllowedItems >> i) & 1;
		nk_bool val = bit ? nk_true : nk_false;
		nk_checkbox_label(ctx, multi_allow_powerup_text[i], &val);
		if (val)
			Netgame.AllowedItems |= (1u << i);
		else
			Netgame.AllowedItems &= ~(1u << i);
	}
}

static void nk_ui_objects_allowed(void)
{
	int running = 1;

	nk_ui_init_once();

	while (running)
	{
		if (!nk_ui_frame("Objects Allowed", nk_vec2(0.4f, 0.6f), nk_ui_build_objects_allowed, &running))
			break;
	}
}

static void nk_ui_build_spawn_with_weapons(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;
	int v;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (nk_ui_take_enter())
		*running = 0;
	if (nk_button_label(ctx, "Back"))
		*running = 0;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_ui_checkbox_ubyte(ctx, "Fusion", &Netgame.FusionSpawn);
	nk_ui_checkbox_ubyte(ctx, "Vulcan", &Netgame.VulcanSpawn);
	nk_ui_checkbox_ubyte(ctx, "Plasma", &Netgame.PlasmaSpawn);
	nk_ui_checkbox_ubyte(ctx, "Spread", &Netgame.SpreadSpawn);

	v = Netgame.LasersSpawn;
	nk_labelf(ctx, NK_TEXT_LEFT, "Quad Laser Level: %d", Netgame.LasersSpawn);
	nk_ui_slider_int(ctx, 0, &v, 4, 1);
	Netgame.LasersSpawn = (ubyte)v;

	nk_ui_checkbox_ubyte(ctx, "Homers", &Netgame.HomersSpawn);
	nk_ui_checkbox_ubyte(ctx, "Smarts", &Netgame.SmartsSpawn);
	nk_ui_checkbox_ubyte(ctx, "Megas", &Netgame.MegasSpawn);
	nk_ui_checkbox_ubyte(ctx, "Bombs", &Netgame.BombsSpawn);
}

static void nk_ui_spawn_with_weapons(void)
{
	int running = 1;

	nk_ui_init_once();

	while (running)
	{
		if (!nk_ui_frame("Spawn Weapons", nk_vec2(0.35f, 0.5f), nk_ui_build_spawn_with_weapons, &running))
			break;
	}
}

static void nk_ui_build_static_weapons(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (nk_ui_take_enter())
		*running = 0;
	if (nk_button_label(ctx, "Back"))
		*running = 0;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_ui_checkbox_ubyte(ctx, "All Weapons", &Netgame.StaticPowerups);
	nk_ui_checkbox_ubyte(ctx, "Fusion", &Netgame.StaticFusion);
	nk_ui_checkbox_ubyte(ctx, "Spreadfire", &Netgame.StaticSpread);
	nk_ui_checkbox_ubyte(ctx, "Vulcan", &Netgame.StaticVulcan);
	nk_ui_checkbox_ubyte(ctx, "Plasma", &Netgame.StaticPlasma);
	nk_ui_checkbox_ubyte(ctx, "Lasers + Quad", &Netgame.StaticLasers);
	nk_ui_checkbox_ubyte(ctx, "Bombs", &Netgame.StaticBombs);
	nk_ui_checkbox_ubyte(ctx, "Missiles", &Netgame.StaticMissiles);
}

static void nk_ui_static_weapons(void)
{
	int running = 1;

	nk_ui_init_once();

	while (running)
	{
		if (!nk_ui_frame("Static Weapons", nk_vec2(0.35f, 0.55f), nk_ui_build_static_weapons, &running))
			break;
	}
}

// ==============================
// Weapon autoselect -- both priority lists side by side. Each order array
// holds weapon indices plus one 255 sentinel; weapons below the sentinel are
// never picked automatically. Moving the sentinel is how you draw that line.
// ==============================

#define NK_UI_AUTOSELECT_NEVER 255
#define NK_UI_AUTOSELECT_ARROW_ROWS 1.2f
#define NK_UI_AUTOSELECT_RANK_ROWS 1.4f

extern void InitWeaponOrdering(void);

static void nk_ui_swap_bytes(ubyte *a, ubyte *b)
{
	ubyte t = *a;

	*a = *b;
	*b = t;
}

// Lasers rank twice: once for the plain gun and once for the same gun with
// quads fitted, because which one you have decides which entry applies.
static const char *nk_ui_autoselect_name(ubyte weapon, int secondary)
{
	if (weapon == NK_UI_AUTOSELECT_NEVER)
		return NULL;
	if (secondary)
		return SECONDARY_WEAPON_NAMES(weapon);
	if (weapon == QUAD_LASER_INDEX)
		return "Lasers (quad fitted)";
	if (weapon == LASER_INDEX)
		return "Lasers (no quad)";
	return PRIMARY_WEAPON_NAMES(weapon);
}

static void nk_ui_autoselect_list(struct nk_context *ctx, const char *title, ubyte *order, int nentries, int secondary)
{
	float arrow_w = (float)s_row_h * NK_UI_AUTOSELECT_ARROW_ROWS;
	float rank_w = (float)s_row_h * NK_UI_AUTOSELECT_RANK_ROWS;
	float name_w = nk_window_get_content_region(ctx).w - arrow_w * 2 - rank_w - ctx->style.window.spacing.x * 4;
	int rank = 0;
	int i;

	if (name_w < rank_w)
		name_w = rank_w;
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_style_push_color(ctx, &ctx->style.text.color, NK_UI_ACCENT_BRIGHT);
	nk_label(ctx, title, NK_TEXT_CENTERED);
	nk_style_pop_color(ctx);

	for (i = 0; i < nentries; i++)
	{
		const char *name = nk_ui_autoselect_name(order[i], secondary);
		char cell[NM_MAX_TEXT_LEN + 1];

		nk_layout_row_begin(ctx, NK_STATIC, (float)s_row_h, 4);
		nk_layout_row_push(ctx, arrow_w);
		if (i > 0)
		{
			if (nk_button_symbol(ctx, NK_SYMBOL_TRIANGLE_UP))
				nk_ui_swap_bytes(&order[i], &order[i - 1]);
		}
		else
			nk_spacing(ctx, 1);
		nk_layout_row_push(ctx, arrow_w);
		if (i + 1 < nentries)
		{
			if (nk_button_symbol(ctx, NK_SYMBOL_TRIANGLE_DOWN))
				nk_ui_swap_bytes(&order[i], &order[i + 1]);
		}
		else
			nk_spacing(ctx, 1);

		nk_layout_row_push(ctx, rank_w);
		if (!name || rank < 0)
			nk_spacing(ctx, 1);
		else
		{
			snprintf(cell, sizeof(cell), "%d.", ++rank);
			nk_style_push_color(ctx, &ctx->style.text.color, NK_UI_ACCENT_BRIGHT);
			nk_label(ctx, cell, NK_TEXT_RIGHT);
			nk_style_pop_color(ctx);
		}

		nk_layout_row_push(ctx, name_w);
		if (!name)
		{
			nk_style_push_color(ctx, &ctx->style.text.color, NK_UI_ACCENT_DIM);
			nk_label(ctx, "-- never autoselect below --", NK_TEXT_LEFT);
			nk_style_pop_color(ctx);
			rank = -1;
		}
		else
			nk_label(ctx, name, NK_TEXT_LEFT);
		nk_layout_row_end(ctx);
	}
}

static void nk_ui_build_weapon_autoselect(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;
	int min_level;
	float half;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 2);
	if (nk_button_label(ctx, "Back") || nk_ui_take_enter())
		*running = 0;
	if (nk_button_label(ctx, "Restore Defaults"))
	{
		InitWeaponOrdering();
		PlayerCfg.LaserAutoselectMinLevel = 1;
	}

	{
		static const char *const autoselect_labels[] = {
			"No autoselect while firing", "Only cycle autoselect weapons",
			"Autoselect after firing", "Classic no-ammo autoselect",
		};
		nk_ui_toggle_row(ctx, 2, autoselect_labels, SDL_arraysize(autoselect_labels));
	}
	nk_ui_checkbox_ubyte(ctx, "No autoselect while firing", &PlayerCfg.NoFireAutoselect);
	nk_ui_checkbox_ubyte(ctx, "Only cycle autoselect weapons", &PlayerCfg.CycleAutoselectOnly);
	nk_ui_checkbox_ubyte(ctx, "Autoselect after firing", &PlayerCfg.SelectAfterFire);
	nk_ui_checkbox_ubyte(ctx, "Classic no-ammo autoselect", &PlayerCfg.ClassicAutoselectWeapon);
	// Selecting after a burst is meaningless unless firing suppresses it.
	if (PlayerCfg.SelectAfterFire)
		PlayerCfg.NoFireAutoselect = 1;

	// The property draws its name inside the widget, so it has to be short
	// enough for half a panel; the sentence above carries the meaning.
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_label(ctx, "Top of a list is picked first. Lasers weaker than this are skipped:", NK_TEXT_LEFT);

	min_level = PlayerCfg.LaserAutoselectMinLevel < 1 ? 1 : PlayerCfg.LaserAutoselectMinLevel;
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 2);
	nk_property_int(ctx, "Laser level", 1, &min_level, MAX_LASER_LEVEL + 1, 1, 1);
	nk_spacing(ctx, 1);
	PlayerCfg.LaserAutoselectMinLevel = (ubyte)min_level;

	half = (nk_window_get_content_region(ctx).w - ctx->style.window.spacing.x) * 0.5f;
	nk_layout_row_begin(ctx, NK_STATIC, (s_row_h + ctx->style.window.spacing.y) * (MAX_PRIMARY_WEAPONS + 3), 2);
	nk_layout_row_push(ctx, half);
	if (nk_group_begin(ctx, "primary", NK_WINDOW_NO_SCROLLBAR))
	{
		nk_ui_autoselect_list(ctx, "PRIMARY", PlayerCfg.PrimaryOrder, MAX_PRIMARY_WEAPONS + 2, 0);
		nk_group_end(ctx);
	}
	nk_layout_row_push(ctx, half);
	if (nk_group_begin(ctx, "secondary", NK_WINDOW_NO_SCROLLBAR))
	{
		nk_ui_autoselect_list(ctx, "SECONDARY", PlayerCfg.SecondaryOrder, MAX_SECONDARY_WEAPONS + 1, 1);
		nk_group_end(ctx);
	}
	nk_layout_row_end(ctx);
}

void nk_ui_weapon_autoselect(void)
{
	int running = 1;

	nk_ui_init_once();

	while (running)
	{
		if (!nk_ui_frame("Weapon Autoselect", nk_vec2(0.75f, 0.8f), nk_ui_build_weapon_autoselect, &running))
			break;
	}
}

// ==============================
// Reticle: style, colour and size beside a live preview
// ==============================

#define RETICLE_STYLES		RET_TYPE_COUNT
#define RETICLE_SIZE_MAX	4
#define RETICLE_CHANNEL_MAX	32	// PlayerCfg.ReticleRGBA runs 0..32
#define RETICLE_SIZE_BASE	32
#define RETICLE_SIZE_STEP	4
#define RETICLE_PREVIEW_FRAC	0.45f
#define RETICLE_LINE_W		2.0f

static void nk_ui_section(struct nk_context *ctx, const char *title);

static const char *const Reticle_names[RETICLE_STYLES] = {
	"Classic", "Classic Reboot", "None", "X", "Dot", "Circle", "Cross V1", "Cross V2", "Angle",
	"Chevron", "Brackets", "Diamond", "Ring & Dot", "Tripod", "Gap Cross", "Halo"
};

static struct nk_color nk_ui_reticle_color(void)
{
	int c[4], i;

	for (i = 0; i < 4; i++)
		c[i] = NK_CLAMP(0, PlayerCfg.ReticleRGBA[i], RETICLE_CHANNEL_MAX) * 255 / RETICLE_CHANNEL_MAX;
	return nk_rgba(c[0], c[1], c[2], 255 - c[3]);	// the game stores a fade: 0 is solid
}

// in-game size, in pixels of the real screen, as show_reticle() works it out
static float nk_ui_reticle_px(void)
{
	return (float)grd_curscreen->sc_h / (RETICLE_SIZE_BASE - PlayerCfg.ReticleSize * RETICLE_SIZE_STEP);
}

static void nk_ui_line(struct nk_command_buffer *b, float x0, float y0, float x1, float y1, struct nk_color c)
{
	nk_stroke_line(b, x0, y0, x1, y1, RETICLE_LINE_W, c);
}

#define RETICLE_PARTS		3
#define RETICLE_REBOOT_BASE	270
#define RETICLE_REBOOT_STEP	20
#define RETICLE_REBOOT_UNIT	65536.0f
#define RETICLE_CIRCLE_SEGS	16

// the classic reticle: the game's own bitmaps, placed as show_reticle() does
static void nk_ui_reticle_classic(struct nk_command_buffer *b, float x, float y)
{
	struct nk_image img;
	grs_bitmap *bm;
	int part, dx, dy, w, h;

	for (part = 0; part < RETICLE_PARTS; part++)
	{
		bm = gauges_classic_reticle_part(part, &dx, &dy, &w, &h);
		if (!bm || !bm->gltexture)
			continue;
		img = nk_subimage_id((int)bm->gltexture->handle, (unsigned short)bm->gltexture->tw, (unsigned short)bm->gltexture->th,
			nk_rect(0, 0, (float)bm->bm_w, (float)bm->bm_h));
		nk_draw_image(b, nk_rect(x + dx, y + dy, (float)w, (float)h), &img, nk_rgba(255, 255, 255, 255));
	}
}

static struct nk_vec2 nk_ui_reboot_point(float x, float y, float k, float vx, float vy)
{
	return nk_vec2(x + vx * k, y - vy * k);	// GL y runs up
}

// Classic Reboot: ogl_draw_vertex_reticle()'s vertices, ready to fire
static void nk_ui_reticle_reboot(struct nk_command_buffer *b, float x, float y, struct nk_color c)
{
	static const float cross[8][2] = { {-4,2}, {-2,0}, {-3,-4}, {-2,-3}, {4,2}, {2,0}, {3,-4}, {2,-3} };
	static const float bars[4][4][2] = {
		{ {-5.5f,-5}, {-6.5f,-7.5f}, {-10,-7}, {-10,-8.7f} },
		{ {-10,-7}, {-10,-8.7f}, {-15,-8.5f}, {-15,-9.5f} },
		{ {5.5f,-5}, {6.5f,-7.5f}, {10,-7}, {10,-8.7f} },
		{ {10,-7}, {10,-8.7f}, {15,-8.5f}, {15,-9.5f} }
	};
	static const float circles[2][2] = { {-10, -2}, {10, -2} };
	float k = (RETICLE_REBOOT_BASE + PlayerCfg.ReticleSize * RETICLE_REBOOT_STEP) / RETICLE_REBOOT_UNIT * grd_curscreen->sc_h;
	struct nk_color dark = nk_rgba(c.r / 2, c.g / 2, c.b / 2, c.a / 2);
	float quad[8];
	int i, j;

	for (i = 0; i < 8; i += 2)
	{
		struct nk_vec2 p0 = nk_ui_reboot_point(x, y, k, cross[i][0], cross[i][1]);
		struct nk_vec2 p1 = nk_ui_reboot_point(x, y, k, cross[i + 1][0], cross[i + 1][1]);

		nk_stroke_line(b, p0.x, p0.y, p1.x, p1.y, RETICLE_LINE_W, c);
	}
	for (i = 0; i < 4; i++)
	{
		static const int strip_order[4] = { 0, 1, 3, 2 };

		for (j = 0; j < 4; j++)
		{
			struct nk_vec2 p = nk_ui_reboot_point(x, y, k, bars[i][strip_order[j]][0], bars[i][strip_order[j]][1]);

			quad[j * 2] = p.x;
			quad[j * 2 + 1] = p.y;
		}
		nk_fill_polygon(b, quad, 4, (i % 2) ? dark : c);	// inner bar lit: one shot ready
	}
	for (i = 0; i < 2; i++)
	{
		struct nk_vec2 p = nk_ui_reboot_point(x, y, k, circles[i][0], circles[i][1]);

		nk_stroke_circle(b, nk_rect(p.x - 2 * k, p.y - 2 * k, 4 * k, 4 * k), RETICLE_LINE_W, i ? dark : c);
	}
}

static void nk_ui_reticle_shape(struct nk_command_buffer *b, int type, float x, float y, float s, struct nk_color c)
{
	struct reticle_prim p[RET_PRIM_MAX];
	int i, n = reticle_shape(type, s, p);

	for (i = 0; i < n; i++)
	{
		float r = p[i].x1;

		if (p[i].kind == RET_PRIM_LINE)
			nk_ui_line(b, x + p[i].x0, y + p[i].y0, x + p[i].x1, y + p[i].y1, c);
		else if (p[i].kind == RET_PRIM_CIRCLE)
			nk_stroke_circle(b, nk_rect(x + p[i].x0 - r, y + p[i].y0 - r, r * 2, r * 2), RETICLE_LINE_W, c);
		else
		{
			r = max(r, 1.5f);
			nk_fill_circle(b, nk_rect(x + p[i].x0 - r, y + p[i].y0 - r, r * 2, r * 2), c);
		}
	}
}

// mirrors the shapes show_reticle() draws for each style
static void nk_ui_draw_reticle(struct nk_command_buffer *b, int type, float x, float y, float s, struct nk_color c)
{
	float h = s / 2, f = s / 5, t = s / 6;

	switch (type)
	{
		case RET_TYPE_CLASSIC:
			nk_ui_reticle_classic(b, x, y);
			break;
		case RET_TYPE_CLASSIC_REBOOT:
			nk_ui_reticle_reboot(b, x, y, c);
			break;
		case RET_TYPE_X:
			nk_ui_line(b, x - h, y - h, x - f, y - f, c);
			nk_ui_line(b, x + h, y - h, x + f, y - f, c);
			nk_ui_line(b, x - h, y + h, x - f, y + f, c);
			nk_ui_line(b, x + h, y + h, x + f, y + f, c);
			break;
		case RET_TYPE_DOT:
			nk_fill_circle(b, nk_rect(x - f, y - f, f * 2, f * 2), c);
			break;
		case RET_TYPE_CIRCLE:
			nk_stroke_circle(b, nk_rect(x - s / 4, y - s / 4, s / 2, s / 2), RETICLE_LINE_W, c);
			break;
		case RET_TYPE_CROSS_V1:
			nk_ui_line(b, x, y - h, x, y + h, c);
			nk_ui_line(b, x - h, y, x + h, y, c);
			break;
		case RET_TYPE_CROSS_V2:
			nk_ui_line(b, x, y - h, x, y - t, c);
			nk_ui_line(b, x, y + h, x, y + t, c);
			nk_ui_line(b, x - h, y, x - t, y, c);
			nk_ui_line(b, x + h, y, x + t, y, c);
			break;
		case RET_TYPE_ANGLE:
			nk_ui_line(b, x, y, x, y + h, c);
			nk_ui_line(b, x, y, x + h, y, c);
			break;
		default:
			nk_ui_reticle_shape(b, type, x, y, s, c);
			break;
	}
}

// a dark "space" box with a few stars and the reticle at its true size
static void nk_ui_reticle_preview(struct nk_context *ctx, float h)
{
	static const float stars[][2] = { {0.12f,0.2f}, {0.8f,0.15f}, {0.3f,0.75f}, {0.7f,0.8f}, {0.9f,0.55f}, {0.05f,0.6f}, {0.55f,0.1f} };
	struct nk_command_buffer *b;
	struct nk_rect r;
	unsigned i;

	nk_layout_row_dynamic(ctx, h, 1);
	if (!nk_widget(&r, ctx))
		return;
	b = nk_window_get_canvas(ctx);
	nk_fill_rect(b, r, NK_UI_ROUNDING, nk_rgba(6, 8, 14, 255));
	nk_stroke_rect(b, r, NK_UI_ROUNDING, 1.0f, nk_ui_shade(30));
	for (i = 0; i < sizeof(stars) / sizeof(stars[0]); i++)
		nk_fill_rect(b, nk_rect(r.x + r.w * stars[i][0], r.y + r.h * stars[i][1], 2, 2), 0.0f, nk_rgba(150, 150, 170, 255));
	nk_ui_draw_reticle(b, PlayerCfg.ReticleType, r.x + r.w / 2, r.y + r.h / 2, nk_ui_reticle_px(), nk_ui_reticle_color());
}

// "<  Cross V2  >" as one control: Left/Right or a click on either half
// steps through the styles, wrapping; A steps forward
static void nk_ui_reticle_style_row(struct nk_context *ctx)
{
	static const float split[] = { 0.42f, 0.58f };
	const struct nk_user_font *font = ctx->style.font;
	struct nk_command_buffer *canvas;
	struct nk_input *in = &ctx->input;
	char text[40];
	struct nk_rect r;
	int focused, step = 0;
	float w;

	nk_layout_row(ctx, NK_DYNAMIC, NK_UI_ROW_HEIGHT, 2, split);
	nk_label(ctx, "Style", NK_TEXT_LEFT);
	focused = nk_ui_nav_add(ctx, NAV_CYCLE, &r);
	if (!nk_widget(&r, ctx))
		return;
	canvas = nk_window_get_canvas(ctx);
	if (nk_input_is_mouse_click_in_rect(in, NK_BUTTON_LEFT, r))
		step = in->mouse.pos.x < r.x + r.w / 2 ? -1 : 1;
	if (focused && s_nav.adjust)
		step = s_nav.adjust;
	if (focused && s_nav.activate)
		step = 1;
	PlayerCfg.ReticleType = (PlayerCfg.ReticleType + RETICLE_STYLES + step) % RETICLE_STYLES;
	nk_fill_rect(canvas, r, NK_UI_ROUNDING, nk_input_is_mouse_hovering_rect(in, r) ? nk_ui_shade(22) : nk_ui_shade(14));
	snprintf(text, sizeof(text), "<   %s   >", Reticle_names[PlayerCfg.ReticleType]);
	w = font->width(font->userdata, font->height, text, nk_strlen(text));
	nk_draw_text(canvas, nk_rect(r.x + (r.w - w) / 2, r.y + (r.h - font->height) / 2, w, font->height),
		text, nk_strlen(text), font, nk_rgba(0, 0, 0, 0), NK_UI_ACCENT_BRIGHT);
	if (focused)
		nk_ui_nav_outline(ctx, r);
}

static void nk_ui_reticle_slider(struct nk_context *ctx, const char *label, int *value, int max, int step)
{
	static const float split[] = { 0.42f, 0.58f };

	nk_layout_row(ctx, NK_DYNAMIC, NK_UI_ROW_HEIGHT, 2, split);
	nk_label(ctx, label, NK_TEXT_LEFT);
	nk_ui_slider_int(ctx, 0, value, max, step);
}

static void nk_ui_build_reticle(struct nk_context *ctx, void *userdata)
{
	static const float panes[] = { 1.0f - RETICLE_PREVIEW_FRAC, RETICLE_PREVIEW_FRAC };
	int *running = (int *)userdata;
	float pane_h = nk_window_get_content_region(ctx).h - (NK_UI_ROW_HEIGHT + ctx->style.window.spacing.y) * 2;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (nk_button_label(ctx, "Done") || nk_ui_take_enter())
		*running = 0;
	nk_layout_row(ctx, NK_DYNAMIC, max(pane_h, NK_UI_ROW_HEIGHT * 8), 2, panes);
	if (nk_group_begin(ctx, "reticle settings", 0))
	{
		nk_ui_section(ctx, "STYLE");
		nk_ui_reticle_style_row(ctx);
		nk_ui_reticle_slider(ctx, "Size", &PlayerCfg.ReticleSize, RETICLE_SIZE_MAX, 1);
		nk_ui_section(ctx, "COLOR");
		nk_ui_reticle_slider(ctx, "Red", &PlayerCfg.ReticleRGBA[0], RETICLE_CHANNEL_MAX, 2);
		nk_ui_reticle_slider(ctx, "Green", &PlayerCfg.ReticleRGBA[1], RETICLE_CHANNEL_MAX, 2);
		nk_ui_reticle_slider(ctx, "Blue", &PlayerCfg.ReticleRGBA[2], RETICLE_CHANNEL_MAX, 2);
		{
			int opacity = RETICLE_CHANNEL_MAX - PlayerCfg.ReticleRGBA[3];

			nk_ui_reticle_slider(ctx, "Opacity", &opacity, RETICLE_CHANNEL_MAX, 2);
			PlayerCfg.ReticleRGBA[3] = RETICLE_CHANNEL_MAX - opacity;
		}
		nk_group_end(ctx);
	}
	if (nk_group_begin(ctx, "reticle preview", NK_WINDOW_NO_SCROLLBAR))
	{
		nk_ui_section(ctx, "PREVIEW");
		nk_ui_reticle_preview(ctx, max(pane_h - NK_UI_ROW_HEIGHT * 3, NK_UI_ROW_HEIGHT * 5));
		nk_group_end(ctx);
	}
}

void nk_ui_reticle_menu(void)
{
	int running = 1;

	nk_ui_init_once();
	while (running)
		if (!nk_ui_frame("Reticle", nk_vec2(0.62f, 0.6f), nk_ui_build_reticle, &running))
			break;
}

// ==============================
// Advanced options
// ==============================

// Pushes/pops the accent color onto every text slot a checkbox/radio label
// can draw from (toggle widgets read style.checkbox/option, not style.text),
// so a checkbox tinted this way actually changes color instead of the push
// silently doing nothing.
static void nk_ui_push_accent_toggle_text(struct nk_context *ctx)
{
	nk_style_push_color(ctx, &ctx->style.checkbox.text_normal, NK_UI_ACCENT);
	nk_style_push_color(ctx, &ctx->style.checkbox.text_hover, NK_UI_ACCENT);
	nk_style_push_color(ctx, &ctx->style.checkbox.text_active, NK_UI_ACCENT);
}

static void nk_ui_pop_accent_toggle_text(struct nk_context *ctx)
{
	nk_style_pop_color(ctx);
	nk_style_pop_color(ctx);
	nk_style_pop_color(ctx);
}

// A game mode's settings, indented a bit and tinted with the accent color so
// they read as clearly distinct from the plain-white mode list above them.
// the same heading newmenu panels draw
static void nk_ui_section(struct nk_context *ctx, const char *title)
{
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (s_head_font.ready)
		nk_style_push_font(ctx, &s_head_font.handle);
	nk_style_push_color(ctx, &ctx->style.text.color, NK_UI_ACCENT_BRIGHT);
	nk_label(ctx, title, NK_TEXT_LEFT);
	nk_style_pop_color(ctx);
	if (s_head_font.ready)
		nk_style_pop_font(ctx);
}

#define NK_UI_TABS_PER_ROW 5

static int nk_ui_tab_strip_rows(int count)
{
	return (count + NK_UI_TABS_PER_ROW - 1) / NK_UI_TABS_PER_ROW;
}

// one cell of a tab strip across the top; wraps every NK_UI_TABS_PER_ROW
static int nk_ui_tab_cell(struct nk_context *ctx, const char *name, int index, int count, int open)
{
	nk_bool on = open;

	if (index % NK_UI_TABS_PER_ROW == 0)
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, min(NK_UI_TABS_PER_ROW, count));
	return nk_selectable_label(ctx, name, NK_TEXT_CENTERED, &on) && on;
}

static void nk_ui_build_turkey_rules(struct nk_context *ctx)
{
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_ui_ubyte_slider(ctx, "Round Length (min): %d", &Netgame.TurkeyRoundMinutes, 1, 30);
	nk_ui_ubyte_slider(ctx, "Turkey Shields: %d", &Netgame.TurkeyShields, 10, 200);
	nk_ui_ubyte_slider(ctx, "Turkey Speed: %d%%", &Netgame.TurkeySpeedPct, 100, 200);
	nk_ui_ubyte_slider(ctx, "Cloak Every (s): %d", &Netgame.TurkeyCloakInterval, 5, 120);
	nk_ui_ubyte_slider(ctx, "Cloak Lasts (s): %d", &Netgame.TurkeyCloakDuration, 0, 60);
	nk_ui_ubyte_slider(ctx, "Min Kills to Win (Hunters): %d", &Netgame.TurkeyMinKills, 1, 100);
	nk_ui_ubyte_slider(ctx, "Extra Kills per Hunter: %d", &Netgame.TurkeyKillsPerHunter, 0, 20);
}

static void nk_ui_build_team_rules(struct nk_context *ctx)
{
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_ui_checkbox_ubyte(ctx, "No Friendly Fire", &Netgame.NoFriendlyFire);
}

// Ported from the legacy net_udp_arcade_menu() (net_udp.c) -- same fields,
// same ranges, just driven by Nuklear sliders/checkboxes directly instead of
// the old menu's stepped-slider-position encoding.
static void nk_ui_build_arcade_rules(struct nk_context *ctx)
{
	int i;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_label(ctx, "Powers That Can Drop", NK_TEXT_LEFT);
	{
		const char *power_labels[NUM_ARCADE_SUPERPOWERS];
		for (i = 0; i < NUM_ARCADE_SUPERPOWERS; i++)
			power_labels[i] = arcade_superpower_menu_name(i);
		nk_ui_toggle_row(ctx, 2, power_labels, NUM_ARCADE_SUPERPOWERS);
	}
	for (i = 0; i < NUM_ARCADE_SUPERPOWERS; i++)
	{
		char label[48];
		snprintf(label, sizeof(label), "%s", arcade_superpower_menu_name(i));
		nk_ui_checkbox_ubyte(ctx, label, &Netgame.ArcadeEnabled[i]);
	}
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);

	nk_ui_ubyte_slider_step(ctx, "Drop Every (s): %d", &Netgame.ArcadeInterval, 5, 60, 5);
	nk_ui_ubyte_slider_step(ctx, "Max Active: %d", &Netgame.ArcadeMaxActive, 2, 20, 2);
	nk_ui_ubyte_slider(ctx, "Warning Countdown (s): %d", &Netgame.ArcadeCountdown, 0, 9);
	nk_ui_ubyte_slider_step(ctx, "Energy Duration (s): %d", &Netgame.ArcadeEnergyTime, 2, 24, 2);
	nk_ui_ubyte_slider(ctx, "Homing Missiles Given: %d", &Netgame.ArcadeHomingCount, 1, 12);
	nk_ui_ubyte_slider(ctx, "Smart Missiles Given: %d", &Netgame.ArcadeSmartCount, 1, 10);
	nk_ui_ubyte_slider(ctx, "Proximity Bombs Given: %d", &Netgame.ArcadeProxyCount, 1, 12);
	nk_ui_ubyte_slider(ctx, "Mega Missiles Given: %d", &Netgame.ArcadeMegaCount, 1, 5);
}

// Survival's pacing is driven by the same Netgame.difficulty field as every
// other mode (see "Game Rules" in Advanced Options) -- this isn't a separate
// Survival-only setting, just a convenience copy so it's visible right where
// you pick Survival instead of only in Advanced Options.
static void nk_ui_build_survival_rules(struct nk_context *ctx)
{
	int v = Netgame.difficulty;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_labelf(ctx, NK_TEXT_LEFT,  "Difficulty: %s", MENU_DIFFICULTY_TEXT(v));
	nk_ui_slider_int(ctx, 0, &v, NDL - 1, 1);
	Netgame.difficulty = (ubyte)v;
}

// King of the Hill and Last Man Standing aren't entries in GMNames -- they're
// netgame toggles that combine with whichever base mode is selected above,
// so they're checkboxes here rather than another radio option.
static void nk_ui_build_koth_rules(struct nk_context *ctx)
{
	int v = Netgame.ScoreGoal;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (Netgame.ScoreGoal == 0)
		nk_label(ctx, "Score Goal: Unlimited", NK_TEXT_LEFT);
	else
		nk_labelf(ctx, NK_TEXT_LEFT,  "Score Goal: %d", Netgame.ScoreGoal * 1000);
	nk_ui_slider_int(ctx, 0, &v, 10, 1);
	nk_ui_ubyte_slider_step(ctx, "Capture Rate (pts/sec): %d", &Netgame.PointCaptureRate, 50, 500, 25);
	Netgame.ScoreGoal = v;
}

static void nk_ui_build_lms_rules(struct nk_context *ctx)
{
	int v = Netgame.DeathmatchShields;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_labelf(ctx, NK_TEXT_LEFT,  "Starting Shields: %d", v * 100);
	nk_ui_slider_int(ctx, 5, &v, 40, 5);
	Netgame.DeathmatchShields = (ubyte)v;
}

enum
{
	MODE_TEAMS = 1,
	MODE_CPUS = 2,		// CPUs know this mode's objective
};

struct nk_ui_mode
{
	const char *group;	// starts a new heading in the picker
	const char *name;
	const char *blurb;
	ubyte gamemode;
	ubyte ctf, koth, lms, arcade_teams;
	ubyte flags;
	void (*rules)(struct nk_context *ctx);
};

// SNG: King of the Hill, Last Man Standing and Team Arcade are netgame
// toggles on the wire; the picker presents them as modes of their own.
static const struct nk_ui_mode Host_modes[] = {
	{ "Free-for-all", "Anarchy", "Everyone for themselves. Most kills wins.",
	  NETGAME_ANARCHY, 0, 0, 0, 0, MODE_CPUS, NULL },
	{ NULL, "King of the Hill", "Hold an energy center to score points.",
	  NETGAME_ANARCHY, 0, 1, 0, 0, MODE_CPUS, nk_ui_build_koth_rules },
	{ NULL, "Last Man Standing", "Big shields, one life. Last ship flying wins.",
	  NETGAME_ANARCHY, 0, 0, 1, 0, MODE_CPUS, nk_ui_build_lms_rules },
	{ NULL, "Bounty", "Only kills on or by the bounty target count.",
	  NETGAME_BOUNTY, 0, 0, 0, 0, MODE_CPUS, NULL },
	{ "Team", "Team Anarchy", "Red against blue. Team kills count against you.",
	  NETGAME_TEAM_ANARCHY, 0, 0, 0, 0, MODE_TEAMS | MODE_CPUS, NULL },
	{ NULL, "Capture the Flag", "Take their flag back to your own base.",
	  NETGAME_TEAM_ANARCHY, 1, 0, 0, 0, MODE_TEAMS | MODE_CPUS, NULL },
	{ NULL, "Turkey Shoot", "One cloaking turkey against every hunter.",
	  NETGAME_TURKEY_SHOOT, 0, 0, 0, 0, MODE_CPUS, nk_ui_build_turkey_rules },
	{ "Arcade", "Arcade", "Free-for-all with super powers dropping in.",
	  NETGAME_ARCADE, 0, 0, 0, 0, MODE_CPUS, nk_ui_build_arcade_rules },
	{ NULL, "Team Arcade", "Team Anarchy with super powers dropping in.",
	  NETGAME_ARCADE, 0, 0, 0, 1, MODE_TEAMS | MODE_CPUS, nk_ui_build_arcade_rules },
	{ "Co-op", "Cooperative", "Clear the level together.",
	  NETGAME_COOPERATIVE, 0, 0, 0, 0, MODE_TEAMS | MODE_CPUS, NULL },
	{ NULL, "Survival", "Hold out against waves of robots together.",
	  NETGAME_SURVIVAL, 0, 0, 0, 0, MODE_CPUS, nk_ui_build_survival_rules },
};

#define NUM_HOST_MODES (sizeof(Host_modes) / sizeof(Host_modes[0]))

static int nk_ui_mode_matches(const struct nk_ui_mode *m)
{
	if (Netgame.gamemode != m->gamemode)
		return 0;
	if (m->gamemode == NETGAME_ARCADE)
		return !Netgame.ArcadeTeams == !m->arcade_teams;
	return !Netgame.CTF == !m->ctf && !Netgame.PointCapture == !m->koth &&
		!Netgame.Deathmatch == !m->lms;
}

// -1: a preset or old config holds a mode the picker no longer offers
static int nk_ui_current_mode(void)
{
	int i;

	for (i = 0; i < NUM_HOST_MODES; i++)
		if (nk_ui_mode_matches(&Host_modes[i]))
			return i;
	return -1;
}

static void nk_ui_select_mode(const struct nk_ui_mode *m)
{
	Netgame.gamemode = m->gamemode;
	Netgame.CTF = m->ctf;
	Netgame.PointCapture = m->koth;
	Netgame.Deathmatch = m->lms;
	if (m->gamemode == NETGAME_ARCADE)
		Netgame.ArcadeTeams = m->arcade_teams;
}

static int nk_ui_mode_allows_cpus(void)
{
	int current = nk_ui_current_mode();

	return current >= 0 && (Host_modes[current].flags & MODE_CPUS);
}

enum { ADV_TAB_RULES, ADV_TAB_POWERUPS, ADV_TAB_SPAWN, ADV_TAB_SNG, ADV_TAB_VISUAL, ADV_TAB_NETWORK, ADV_TABS };

static const char *const Advanced_tabs[ADV_TABS] = { "Game Rules", "Powerups & Weapons", "Spawn Settings", "SNG Toggles", "Visual & HUD", "Network Settings" };

static int s_advanced_tab;

// tab strip on top; the open tab fills the group the caller begins below it
#define ADV_TAB_LIST_FRAC	0.27f

// SNG: tabs listed down the left, the open tab's group fills the right
static int nk_ui_advanced_tabs(struct nk_context *ctx)
{
	static const float widths[] = { ADV_TAB_LIST_FRAC, 1.0f - ADV_TAB_LIST_FRAC };
	float row = NK_UI_ROW_HEIGHT + ctx->style.window.spacing.y;
	int tabs = net_udp_solo() ? ADV_TAB_NETWORK : ADV_TABS;	// offline: no Network tab
	float pane_h = nk_window_get_content_region(ctx).h - row - ctx->style.window.padding.y * 2;
	int i;

	if (s_advanced_tab >= tabs)
		s_advanced_tab = 0;
	// gamepad bumpers arrive as Page Up/Down
	if (nk_input_is_key_pressed(&ctx->input, NK_KEY_SCROLL_DOWN))
		s_advanced_tab = (s_advanced_tab + 1) % tabs;
	if (nk_input_is_key_pressed(&ctx->input, NK_KEY_SCROLL_UP))
		s_advanced_tab = (s_advanced_tab + tabs - 1) % tabs;
	nk_layout_row(ctx, NK_DYNAMIC, max(pane_h, row * 6), 2, widths);
	if (nk_group_begin(ctx, "advtabs", NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR))
	{
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
		for (i = 0; i < tabs; i++)
		{
			nk_bool on = i == s_advanced_tab;

			if (nk_selectable_label(ctx, Advanced_tabs[i], NK_TEXT_LEFT, &on) && on)
				s_advanced_tab = i;
		}
		nk_group_end(ctx);
	}
	return s_advanced_tab;
}

static void nk_ui_build_advanced_options(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;
	char port_text[6];
	int tab;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (nk_ui_take_enter())
		*running = 0;
	if (nk_button_label(ctx, "Back"))
		*running = 0;

	tab = nk_ui_advanced_tabs(ctx);
	if (!nk_group_begin(ctx, "advanced", NK_WINDOW_BORDER))
		return;

	if (tab == ADV_TAB_RULES)
	{
		int v;
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);

		v = Netgame.difficulty;
		nk_labelf(ctx, NK_TEXT_LEFT, "Difficulty: %s", MENU_DIFFICULTY_TEXT(v));
		nk_ui_slider_int(ctx, 0, &v, NDL - 1, 1);
		Netgame.difficulty = (ubyte)v;

		v = Netgame.control_invul_time / 5 / F1_0 / 60;
		nk_labelf(ctx, NK_TEXT_LEFT, "Reactor Life: %d min", Netgame.control_invul_time / F1_0 / 60);
		nk_ui_slider_int(ctx, 0, &v, 10, 1);
		Netgame.control_invul_time = v * 5 * F1_0 * 60;

		v = Netgame.PlayTimeAllowed;
		nk_labelf(ctx, NK_TEXT_LEFT, "Max time: %d min", Netgame.PlayTimeAllowed * 5);
		nk_ui_slider_int(ctx, 0, &v, 10, 1);
		Netgame.PlayTimeAllowed = v;

		v = Netgame.KillGoal;
		nk_labelf(ctx, NK_TEXT_LEFT, "Kill Goal: %d kills", Netgame.KillGoal * 5);
		nk_ui_slider_int(ctx, 0, &v, 10, 1);
		Netgame.KillGoal = v;

	}

	if (tab == ADV_TAB_POWERUPS)
	{
		int v;
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);

		v = Netgame.PrimaryDupFactor - 1;
		if (Netgame.PrimaryDupFactor < 2)
			nk_label(ctx, "Extra Primaries: None", NK_TEXT_LEFT);
		else
			nk_labelf(ctx, NK_TEXT_LEFT, "Extra Primaries: x%d", Netgame.PrimaryDupFactor);
		nk_ui_slider_int(ctx, 0, &v, 7, 1);
		Netgame.PrimaryDupFactor = (ubyte)(v + 1);

		v = Netgame.SecondaryDupFactor - 1;
		if (Netgame.SecondaryDupFactor < 2)
			nk_label(ctx, "Extra Secondaries: None", NK_TEXT_LEFT);
		else
			nk_labelf(ctx, NK_TEXT_LEFT, "Extra Secondaries: x%d", Netgame.SecondaryDupFactor);
		nk_ui_slider_int(ctx, 0, &v, 7, 1);
		Netgame.SecondaryDupFactor = (ubyte)(v + 1);

		v = Netgame.SecondaryCapFactor;
		nk_labelf(ctx, NK_TEXT_LEFT, "Cap Secondaries: %s", Netgame.SecondaryCapFactor == 0 ? "Uncapped" : (Netgame.SecondaryCapFactor == 1 ? "Max Six" : "Max Two"));
		nk_ui_slider_int(ctx, 0, &v, 2, 1);
		Netgame.SecondaryCapFactor = (ubyte)v;

		nk_ui_checkbox_ubyte(ctx, "Low Vulcan Ammo (333)", &Netgame.LowVulcan);

		nk_label(ctx, "Gauss Ammo Style", NK_TEXT_LEFT);
		if (nk_option_label(ctx, "Duplicating (D2)", Netgame.GaussAmmoStyle == GAUSS_STYLE_DUPLICATING)) Netgame.GaussAmmoStyle = GAUSS_STYLE_DUPLICATING;
		if (nk_option_label(ctx, "Original (Depleting)", Netgame.GaussAmmoStyle == GAUSS_STYLE_DEPLETING)) Netgame.GaussAmmoStyle = GAUSS_STYLE_DEPLETING;
		if (nk_option_label(ctx, "Dropping Picked Up", Netgame.GaussAmmoStyle == GAUSS_STYLE_STEADY_RECHARGING)) Netgame.GaussAmmoStyle = GAUSS_STYLE_STEADY_RECHARGING;
		if (nk_option_label(ctx, "Respawning", Netgame.GaussAmmoStyle == GAUSS_STYLE_STEADY_RESPAWNING)) Netgame.GaussAmmoStyle = GAUSS_STYLE_STEADY_RESPAWNING;

		if (nk_button_label(ctx, "Set Objects Allowed"))
			nk_ui_defer(nk_ui_objects_allowed);
		if (nk_button_label(ctx, "Start Mission With"))
			nk_ui_defer(nk_ui_spawn_with_weapons);
		if (nk_button_label(ctx, "Select Static Weapons"))
			nk_ui_defer(nk_ui_static_weapons);

	}

	if (tab == ADV_TAB_SPAWN)
	{
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
		nk_label(ctx, "Spawn Style", NK_TEXT_LEFT);
		if (nk_option_label(ctx, "No Invuln", Netgame.SpawnStyle == SPAWN_STYLE_NO_INVUL)) Netgame.SpawnStyle = SPAWN_STYLE_NO_INVUL;
		if (nk_option_label(ctx, "Half Second Invuln", Netgame.SpawnStyle == SPAWN_STYLE_SHORT_INVUL)) Netgame.SpawnStyle = SPAWN_STYLE_SHORT_INVUL;
		if (nk_option_label(ctx, "Two Second Invuln", Netgame.SpawnStyle == SPAWN_STYLE_LONG_INVUL)) Netgame.SpawnStyle = SPAWN_STYLE_LONG_INVUL;
		if (nk_option_label(ctx, "Preview", Netgame.SpawnStyle == SPAWN_STYLE_PREVIEW)) Netgame.SpawnStyle = SPAWN_STYLE_PREVIEW;

		nk_label(ctx, "Spawn Logic", NK_TEXT_LEFT);
		nk_ui_checkbox_ubyte(ctx, "Redux: New Spawn Location Algorithm", &Netgame.NewSpawnAlgorithm);
		nk_ui_checkbox_ubyte(ctx, "Smaller Map Spawning", &Netgame.SmallerSpawn);
	}

	if (tab == ADV_TAB_SNG)
	{
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
		nk_ui_checkbox_ubyte(ctx, "No Weapon Stun", &Netgame.WeaponStun);
		nk_ui_checkbox_ubyte(ctx, "No Fusion Flash", &Netgame.PurpleFlash);
		nk_ui_checkbox_ubyte(ctx, "Vulcan Overheat", &Netgame.VulcanShake);
		nk_ui_checkbox_ubyte(ctx, "No Fusion Shake", &Netgame.FusionShake);
		nk_ui_checkbox_ubyte(ctx, "Fast Doors", &Netgame.FastDoor);
		nk_ui_checkbox_ubyte(ctx, "Dark Smart Blobs", &Netgame.DarkSmartBlobs);
		nk_ui_checkbox_ubyte(ctx, "Quiet Fan", &Netgame.QuietFan);
	}

	if (tab == ADV_TAB_VISUAL)
	{
		int show_on_map;
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);

		nk_ui_checkbox_ubyte(ctx, "Respawn Concussions", &Netgame.RespawnConcs);
		nk_ui_checkbox_ubyte(ctx, "All Players Blue", &Netgame.FairColors);
		nk_ui_checkbox_ubyte(ctx, "Allow Colored Dynamic Lighting", &Netgame.AllowColoredLighting);
		nk_ui_checkbox_ubyte(ctx, "Allow Preferred Colors", &Netgame.AllowPreferredColors);

		{
			int v = max(0, Netgame.HomingUpdateRate - 20);
			nk_labelf(ctx, NK_TEXT_LEFT, "Homing Update Rate: %d", Netgame.HomingUpdateRate);
			nk_ui_slider_int(ctx, 0, &v, 10, 1);
			Netgame.HomingUpdateRate = (ubyte)(v + 20);
		}

		if (!net_udp_solo())		// hit confirmation from other machines
			nk_ui_checkbox_ubyte(ctx, "Only Show Confirmed Hit Sparks", &Netgame.RemoteHitSpark);
		nk_ui_checkbox_ubyte(ctx, "Allow Custom Models/Textures", &Netgame.AllowCustomModelsTextures);
		nk_ui_checkbox_ubyte(ctx, "Reduced Flash Effects", &Netgame.ReducedFlash);
		nk_ui_checkbox_ubyte(ctx, "Lock FOV to Vanilla", &Netgame.DisableFOVChange);
		nk_ui_checkbox_short(ctx, "Bright Player Ships", &Netgame.BrightPlayers);
		nk_ui_checkbox_short(ctx, "Show Enemy Names on HUD", &Netgame.ShowEnemyNames);
		nk_ui_checkbox_ubyte(ctx, "Alternate Colors (Ships 6 & 7)", &Netgame.BlackAndWhitePyros);

		show_on_map = (Netgame.game_flags & NETGAME_FLAG_SHOW_MAP) ? 1 : 0;
		{
			nk_bool val = show_on_map ? nk_true : nk_false;
			nk_checkbox_label(ctx, TXT_SHOW_ON_MAP, &val);
			show_on_map = val;
		}
		if (show_on_map)
			Netgame.game_flags |= NETGAME_FLAG_SHOW_MAP;
		else
			Netgame.game_flags &= ~NETGAME_FLAG_SHOW_MAP;

	}

	if (!net_udp_solo() && tab == ADV_TAB_NETWORK)
	{
		int v;
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);

		v = Netgame.PacketsPerSec;
		nk_property_int(ctx, "Packets per second", 2, &v, MAX_PPS, 1, 1);
		Netgame.PacketsPerSec = (short)v;

		strncpy(port_text, net_udp_get_my_port_buf(), sizeof(port_text) - 1);
		port_text[sizeof(port_text) - 1] = '\0';
		nk_label(ctx, "Network port", NK_TEXT_LEFT);
		nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, port_text, sizeof(port_text), nk_filter_decimal);
		strncpy(net_udp_get_my_port_buf(), port_text, 5);
		net_udp_get_my_port_buf()[5] = '\0';

#ifdef USE_TRACKER
		nk_ui_checkbox_ubyte(ctx, "Track this game", &Netgame.Tracker);
#endif
		nk_ui_checkbox_ubyte(ctx, "Retro Protocol (p2p, etc.)", &Netgame.RetroProtocol);

	}
	nk_group_end(ctx);
}

void nk_ui_advanced_options(void)
{
	int running = 1;

	nk_ui_init_once();

	while (running)
	{
		if (!nk_ui_frame("Advanced Options", nk_vec2(0.62f, 0.82f), nk_ui_build_advanced_options, &running))
			break;
	}
}

// ==============================
// Netgame presets -- ported from upstream dxx-redux's Save/Load Preset
// feature (net_udp.c's load_preset()/save_preset()), reimplemented for the
// Nuklear UI. A preset is a "<name>.ngs" text file of key=value lines in
// the write directory, holding every setting on the hosting screen (this
// fork's SNG fields included, which upstream's version predates).
// ==============================

// One X-macro entry per plain integer-like Netgame field a preset should
// capture. Keeping a single list drives both the writer and the reader, so
// adding a field to a preset never means touching two duplicated switches.
#define NK_UI_PRESET_FIELDS NETGAME_SETTING_FIELDS

#define NK_UI_PRESET_EXT ".ngs"
#define NK_UI_PRESET_LIST_MAX 64
#define NK_UI_PRESET_NAME_LEN 32

static void nk_ui_preset_write(PHYSFS_file *file)
{
	int i;

#define NK_UI_PRESET_WRITE_ONE(field) PHYSFSX_printf(file, #field "=%d\n", (int)Netgame.field);
	NK_UI_PRESET_FIELDS(NK_UI_PRESET_WRITE_ONE)
#undef NK_UI_PRESET_WRITE_ONE

	for (i = 0; i < NUM_ARCADE_SUPERPOWERS; i++)
		PHYSFSX_printf(file, "ArcadeEnabled%d=%d\n", i, Netgame.ArcadeEnabled[i]);
}

static void nk_ui_preset_apply_field(const char *token, const char *value)
{
	long v;
	int idx;

	v = strtol(value, NULL, 10);

#define NK_UI_PRESET_READ_ONE(field) if (!strcmp(token, #field)) { Netgame.field = (__typeof__(Netgame.field))v; return; }
	NK_UI_PRESET_FIELDS(NK_UI_PRESET_READ_ONE)
#undef NK_UI_PRESET_READ_ONE

	if (sscanf(token, "ArcadeEnabled%d", &idx) == 1 && idx >= 0 && idx < NUM_ARCADE_SUPERPOWERS)
		Netgame.ArcadeEnabled[idx] = (ubyte)v;
}

static void nk_ui_preset_read(PHYSFS_file *file)
{
	char line[128];

	while (!PHYSFS_eof(file))
	{
		char *token, *value, *ptr;

		memset(line, 0, sizeof(line));
		PHYSFSX_gets(file, line);
		ptr = line;
		while (isspace((unsigned char)*ptr))
			ptr++;
		if (!*ptr)
			continue;
		token = strtok(ptr, "=");
		value = strtok(NULL, "=");
		if (!token || !value)
			continue;
		nk_ui_preset_apply_field(token, value);
	}
}

static void nk_ui_preset_path(char *out, size_t outsz, const char *name)
{
	snprintf(out, outsz, "%s" NK_UI_PRESET_EXT, name);
}

struct nk_ui_preset_list
{
	char names[NK_UI_PRESET_LIST_MAX][NK_UI_PRESET_NAME_LEN];
	int count;
};

static int nk_ui_preset_name_cmp(const void *a, const void *b)
{
	return strcasecmp((const char *)a, (const char *)b);
}

static void nk_ui_preset_scan(struct nk_ui_preset_list *list)
{
	char **found = PHYSFS_enumerateFiles("");
	char **f;
	size_t ext_len = strlen(NK_UI_PRESET_EXT);

	list->count = 0;
	if (!found)
		return;
	for (f = found; *f && list->count < NK_UI_PRESET_LIST_MAX; f++)
	{
		size_t len = strlen(*f);

		if (len <= ext_len || strcasecmp(*f + len - ext_len, NK_UI_PRESET_EXT))
			continue;
		len -= ext_len;
		if (len >= NK_UI_PRESET_NAME_LEN)
			len = NK_UI_PRESET_NAME_LEN - 1;
		memcpy(list->names[list->count], *f, len);
		list->names[list->count][len] = '\0';
		list->count++;
	}
	PHYSFS_freeList(found);
	if (list->count > 1)
		qsort(list->names, list->count, NK_UI_PRESET_NAME_LEN, nk_ui_preset_name_cmp);
}

struct nk_ui_load_preset_state
{
	int running;
	int selected;
	struct nk_ui_preset_list list;
};

static void nk_ui_build_load_preset(struct nk_context *ctx, void *userdata)
{
	struct nk_ui_load_preset_state *st = (struct nk_ui_load_preset_state *)userdata;
	int i;
	int has_selection = st->selected >= 0 && st->selected < st->list.count;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 3);
	if (nk_button_label(ctx, "Back"))
		st->running = 0;
	if (nk_button_label(ctx, "Load") && has_selection)
	{
		char path[NK_UI_PRESET_NAME_LEN + 8];
		PHYSFS_file *file = NULL;

		nk_ui_preset_path(path, sizeof(path), st->list.names[st->selected]);
		if (PHYSFSX_exists(path, 0))
			file = PHYSFSX_openReadBuffered(path);
		if (file)
		{
			nk_ui_preset_read(file);
			PHYSFS_close(file);
			st->running = 0;
		}
	}
	if (nk_button_label(ctx, "Delete") && has_selection)
	{
		char path[NK_UI_PRESET_NAME_LEN + 8];

		nk_ui_preset_path(path, sizeof(path), st->list.names[st->selected]);
		PHYSFS_delete(path);
		nk_ui_preset_scan(&st->list);
		st->selected = -1;
	}

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (st->list.count == 0)
	{
		nk_label(ctx, "No saved presets", NK_TEXT_LEFT);
		return;
	}
	for (i = 0; i < st->list.count; i++)
	{
		nk_bool chosen = i == st->selected;

		if (nk_selectable_label(ctx, st->list.names[i], NK_TEXT_LEFT, &chosen) && chosen)
			st->selected = i;
	}
}

static void nk_ui_load_preset(void)
{
	struct nk_ui_load_preset_state st;

	st.running = 1;
	st.selected = -1;
	nk_ui_preset_scan(&st.list);
	nk_ui_init_once();
	while (st.running)
	{
		if (!nk_ui_frame("Load Preset", nk_vec2(0.4f, 0.6f), nk_ui_build_load_preset, &st))
			break;
	}
}

struct nk_ui_save_preset_state
{
	int running;
	char name[NK_UI_PRESET_NAME_LEN];
};

static void nk_ui_build_save_preset(struct nk_context *ctx, void *userdata)
{
	struct nk_ui_save_preset_state *st = (struct nk_ui_save_preset_state *)userdata;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 2);
	if (nk_button_label(ctx, "Cancel"))
		st->running = 0;
	if ((nk_button_label(ctx, "Save") || nk_ui_take_enter()) && st->name[0])
	{
		char path[NK_UI_PRESET_NAME_LEN + 8];
		PHYSFS_file *file;

		nk_ui_preset_path(path, sizeof(path), st->name);
		file = PHYSFSX_openWriteBuffered(path);
		if (file)
		{
			nk_ui_preset_write(file);
			PHYSFS_close(file);
			st->running = 0;
		}
	}

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_label(ctx, "Preset Name", NK_TEXT_LEFT);
	nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, st->name, sizeof(st->name), nk_filter_default);
}

static void nk_ui_save_preset(void)
{
	struct nk_ui_save_preset_state st;

	memset(&st, 0, sizeof(st));
	st.running = 1;
	nk_ui_init_once();
	while (st.running)
	{
		if (!nk_ui_frame("Save Preset", nk_vec2(0.35f, 0.3f), nk_ui_build_save_preset, &st))
			break;
	}
}

// ==============================
// Hosting setup
// ==============================

struct hosting_ui_state
{
	int solo;		// Singleplayer: offline against CPUs
	int running;
	int started;
	int start_requested;
	char slevel[12];
};


static void nk_ui_build_host_header(struct nk_context *ctx, struct hosting_ui_state *st)
{
	static const float widths[] = { 0.12f, 0.48f, 0.2f, 0.2f };
	static const float solo_widths[] = { 0.6f, 0.2f, 0.2f };
	char level_label[32];

	snprintf(level_label, sizeof(level_label), "%s (1-%d)", TXT_LEVEL_, Last_level);
	if (st->solo)
	{
		nk_layout_row(ctx, NK_DYNAMIC, NK_UI_ROW_HEIGHT, 3, solo_widths);
		nk_label(ctx, Netgame.mission_title, NK_TEXT_LEFT);
	}
	else
	{
		nk_layout_row(ctx, NK_DYNAMIC, NK_UI_ROW_HEIGHT, 4, widths);
		nk_label(ctx, "Name", NK_TEXT_LEFT);
		nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, Netgame.game_name, NETGAME_NAME_LEN + 1, nk_filter_default);
	}
	nk_label(ctx, level_label, NK_TEXT_RIGHT);
	nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, st->slevel, sizeof(st->slevel), nk_filter_decimal);
	Netgame.levelnum = atoi(st->slevel);
}

static void nk_ui_build_mode_list(struct nk_context *ctx, int current)
{
	int i;

	for (i = 0; i < NUM_HOST_MODES; i++)
	{
		const struct nk_ui_mode *m = &Host_modes[i];
		nk_bool selected = i == current;

		if (m->group)
			nk_ui_section(ctx, m->group);
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
		if (nk_selectable_label(ctx, m->name, NK_TEXT_LEFT, &selected) && selected)
			nk_ui_select_mode(m);
	}
}

static void nk_ui_build_players(struct nk_context *ctx)
{
	int limit = Netgame.gamemode == NETGAME_COOPERATIVE ? 4 : Netgame.max_numobservers ? 7 : 8;
	int watching = !!Host_watches;
	int v;

	nk_ui_section(ctx, "PLAYERS");
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	v = Host_watches;
	nk_checkbox_label(ctx, "Host as an observer", &v);
	Host_watches = watching = v;

	// SNG: a watching host still holds slot 0, so seats are one fewer
	Netgame.max_numplayers = max(2 + watching, min(Netgame.max_numplayers, limit));
	v = Netgame.max_numplayers - watching;
	nk_labelf(ctx, NK_TEXT_LEFT, "Maximum players: %d", v);
	nk_ui_slider_int(ctx, 2, &v, limit - watching, 1);
	Netgame.max_numplayers = (ubyte)(v + watching);

	// SNG: CPUs take seats at start; a human joining a full game bumps one
	Netgame.CpuCount = min(Netgame.CpuCount, Netgame.max_numplayers - 1);
	if (!nk_ui_mode_allows_cpus())
	{
		Netgame.CpuCount = 0;
		nk_label(ctx, "CPU players: not available in this mode yet", NK_TEXT_LEFT);
	}
	else
	{
		v = Netgame.CpuCount;
		nk_labelf(ctx, NK_TEXT_LEFT, "CPU players: %d", Netgame.CpuCount);
		nk_ui_slider_int(ctx, 0, &v, Netgame.max_numplayers - 1, 1);
		Netgame.CpuCount = (ubyte)v;
	}
	if (Netgame.CpuCount)
	{
		v = Netgame.CpuSkill;
		nk_labelf(ctx, NK_TEXT_LEFT, "CPU skill: %s", duelbot_tier_name(Netgame.CpuSkill));
		nk_ui_slider_int(ctx, 0, &v, DUEL_TIERS - 1, 1);
		Netgame.CpuSkill = (ubyte)v;
	}

	v = Netgame.max_numobservers;
	nk_labelf(ctx, NK_TEXT_LEFT, "Maximum observers: %d", Netgame.max_numobservers);
	nk_ui_slider_int(ctx, 0, &v, MAX_OBSERVERS, 2);
	Netgame.max_numobservers = (ubyte)v;
	if (!Netgame.max_numobservers)
		return;
	{
		static const char *const obs_labels[] = { "Broadcast delay", "Minimal observer info" };
		nk_ui_toggle_row(ctx, 2, obs_labels, SDL_arraysize(obs_labels));
	}
	nk_ui_checkbox_ubyte(ctx, "Broadcast delay", &Netgame.obs_delay);
	nk_ui_checkbox_ubyte(ctx, "Minimal observer info", &Netgame.obs_min);
}

#define SOLO_COOP_CPUS	3	// co-op caps a game at four ships

// Singleplayer: you plus however many CPUs; the seat count follows
static void nk_ui_build_cpu_opponents(struct nk_context *ctx)
{
	int coop = Netgame.gamemode == NETGAME_COOPERATIVE || Netgame.gamemode == NETGAME_SURVIVAL;
	int most = coop ? SOLO_COOP_CPUS : MAX_PLAYERS - 1;
	int v = min((int)Netgame.CpuCount, most);

	nk_ui_section(ctx, coop ? "CPU PARTNERS" : "CPU OPPONENTS");
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_labelf(ctx, NK_TEXT_LEFT, "CPU players: %d", v);
	nk_ui_slider_int(ctx, 0, &v, most, 1);
	Netgame.CpuCount = (ubyte)v;
	Netgame.max_numplayers = (ubyte)(v + 1);
	if (!v)
		return;
	v = Netgame.CpuSkill;
	nk_labelf(ctx, NK_TEXT_LEFT, "CPU skill: %s", duelbot_tier_name(Netgame.CpuSkill));
	nk_ui_slider_int(ctx, 0, &v, DUEL_TIERS - 1, 1);
	Netgame.CpuSkill = (ubyte)v;
}

static void nk_ui_build_access(struct nk_context *ctx)
{
	int closed = (Netgame.game_flags & NETGAME_FLAG_CLOSED) != 0;
	int restricted = Netgame.RefusePlayers != 0;

	nk_ui_section(ctx, "ACCESS");
	{
		static const char *const access_labels[] = { "Open", "Closed", "Restricted" };
		nk_ui_toggle_row(ctx, 3, access_labels, SDL_arraysize(access_labels));
	}
	if (nk_option_label(ctx, "Open", !closed && !restricted)) { Netgame.game_flags &= ~NETGAME_FLAG_CLOSED; Netgame.RefusePlayers = 0; }
	if (nk_option_label(ctx, "Closed", closed)) { Netgame.game_flags |= NETGAME_FLAG_CLOSED; Netgame.RefusePlayers = 0; }
	if (nk_option_label(ctx, "Restricted", restricted)) { Netgame.game_flags &= ~NETGAME_FLAG_CLOSED; Netgame.RefusePlayers = 1; }
}

static void nk_ui_build_mode_panel(struct nk_context *ctx, int current)
{
	const struct nk_ui_mode *m;

	if (current < 0)
	{
		nk_ui_section(ctx, "Pick a game mode on the left.");
		return;
	}
	m = &Host_modes[current];
	nk_ui_section(ctx, m->name);
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_label(ctx, m->blurb, NK_TEXT_LEFT);
	if (m->flags & MODE_TEAMS)
		nk_ui_build_team_rules(ctx);
	if (m->rules)
		m->rules(ctx);
}

static void nk_ui_try_start(struct hosting_ui_state *st)
{
	if (Netgame.levelnum < Last_secret_level || Netgame.levelnum > Last_level || !Netgame.levelnum)
	{
		Netgame.levelnum = 1;
		strcpy(st->slevel, "1");
		return;
	}
	st->start_requested = 1;
}

static void nk_ui_build_host_buttons(struct nk_context *ctx, struct hosting_ui_state *st)
{
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 5);
	if (nk_button_label(ctx, "Load Preset"))
		nk_ui_defer(nk_ui_load_preset);
	if (nk_button_label(ctx, "Save Preset"))
		nk_ui_defer(nk_ui_save_preset);
	if (nk_button_label(ctx, "Advanced..."))
		nk_ui_defer(nk_ui_advanced_options);
	if (nk_button_label(ctx, "Cancel"))
		st->running = 0;
	if (nk_button_label(ctx, "Start Game") || nk_ui_take_enter())
		nk_ui_try_start(st);
}

#define HOST_LIST_WIDTH		0.3f
#define HOST_FIXED_ROWS		2	// header and buttons
#define HOST_MIN_PANE_ROWS	4

static void nk_ui_build_hosting(struct nk_context *ctx, void *userdata)
{
	struct hosting_ui_state *st = (struct hosting_ui_state *)userdata;
	float row = NK_UI_ROW_HEIGHT + ctx->style.window.spacing.y;
	float pane_h = nk_window_get_content_region(ctx).h - row * (HOST_FIXED_ROWS + 1)
		- ctx->style.window.padding.y * 2;
	int current = nk_ui_current_mode();
	static const float widths[] = { HOST_LIST_WIDTH, 1.0f - HOST_LIST_WIDTH };

	nk_ui_build_host_header(ctx, st);

	nk_layout_row(ctx, NK_DYNAMIC, max(pane_h, row * HOST_MIN_PANE_ROWS), 2, widths);
	if (nk_group_begin(ctx, "modes", NK_WINDOW_BORDER))
	{
		nk_ui_build_mode_list(ctx, current);
		nk_group_end(ctx);
	}
	if (nk_group_begin(ctx, "settings", NK_WINDOW_BORDER))
	{
		nk_ui_build_mode_panel(ctx, current);
		if (st->solo)
			nk_ui_build_cpu_opponents(ctx);
		else
		{
			nk_ui_build_players(ctx);
			nk_ui_build_access(ctx);
		}
		nk_group_end(ctx);
	}

	nk_ui_build_host_buttons(ctx, st);
}

static int nk_ui_run_hosting(const char *title, int solo)
{
	struct hosting_ui_state st;

	nk_ui_init_once();

	// Release input grab and show the OS cursor -- same call the legacy
	// newmenu system makes when a menu window opens (see newmenu.c), needed
	// here too since we bypass that system entirely. This is the sole
	// top-level entry point into the Nuklear UI (Advanced Options and the
	// weapon/object toggle screens are always reached from here), so this
	// is the only place that needs to call it.
	event_toggle_focus(0);

	memset(&st, 0, sizeof(st));
	st.running = 1;
	st.solo = solo;
	snprintf(st.slevel, sizeof(st.slevel), "%d", Netgame.levelnum > 0 ? Netgame.levelnum : 1);

	while (st.running)
	{
		if (!nk_ui_frame(title, nk_vec2(0.7f, 0.8f), nk_ui_build_hosting, &st))
			break;
		if (st.start_requested)
		{
			st.start_requested = 0;
			if (net_udp_start_game())
			{
				st.started = 1;
				st.running = 0;
			}
		}
	}

	return st.started;
}

int nk_ui_hosting_setup(void)
{
	return nk_ui_run_hosting("Host Game", 0);
}

int nk_ui_singleplayer_setup(void)
{
	return nk_ui_run_hosting("Singleplayer", 1);
}

// ==============================
// Join Game browser. Only the LIST and its rendering are new here --
// selecting a row hands off to the existing net_udp_game_connect() state
// machine (NAT punch, ICE, tracker brokering, retry timing) via
// net_udp_nk_begin_join()/net_udp_game_connect() exactly as the legacy
// net_udp_list_join_poll() screen always has. Nothing about that machine is
// reimplemented or touched here.
// ==============================

// Snapshot of the row the "Info" button was pressed on, since Active_udp_
// games[] can shift (games appearing/disappearing) while that screen is up.
static UDP_netgame_info_lite s_join_info_snapshot;
// Set by the info screen's Join button; the browser starts the join.
static int s_join_info_requested;

#define NK_UI_GOOD    nk_rgb(90, 200, 90)
#define NK_UI_WARN    nk_rgb(230, 170, 40)
#define NK_UI_BAD     nk_rgb(220, 60, 60)
#define NK_UI_UNKNOWN nk_rgb(130, 130, 130)
// Lit and unlit rules flags, as show_netplayerinfo() draws them in game.
#define NK_UI_FLAG_ON  nk_rgb(206, 206, 206)
#define NK_UI_FLAG_OFF nk_rgb(99, 99, 99)
#define NK_UI_INFO_LINE_SPACING 1.25f
#define NK_UI_INFO_LEFT_LINES 8
#define NK_UI_INFO_FLAG_ROWS 6
#define NK_UI_INFO_FLAG_COLS 3
#define NK_UI_INFO_SNG_ROWS 5
// Left column, a blank line, then the SNG toggle grid.
#define NK_UI_INFO_BODY_LINES (NK_UI_INFO_LEFT_LINES + 1 + NK_UI_INFO_SNG_ROWS)
#define NK_UI_INFO_HEAD_LINES 3
#define NK_UI_INFO_TEXT_LEN 32
#define NK_UI_DEFAULT_HOMING_RATE 25
#define NK_UI_DEFAULT_AMMO_STYLE 1

static int nk_ui_game_is_open(const UDP_netgame_info_lite *g)
{
	return g->game_status == NETSTAT_PLAYING && !g->RefusePlayers && !(g->game_flags & NETGAME_FLAG_CLOSED);
}

static const char *nk_ui_game_status_text(const UDP_netgame_info_lite *g)
{
	if (g->game_status == NETSTAT_STARTING)
		return "FORMING";
	if (g->game_status != NETSTAT_PLAYING)
		return "BETWEEN";
	if (g->RefusePlayers)
		return "RESTRICT";
	if (g->game_flags & NETGAME_FLAG_CLOSED)
		return "CLOSED";
	return "OPEN";
}

static struct nk_color nk_ui_game_status_color(const UDP_netgame_info_lite *g)
{
	if (nk_ui_game_is_open(g))
		return NK_UI_GOOD;
	if (g->game_status == NETSTAT_PLAYING)
		return NK_UI_BAD;
	return NK_UI_ACCENT_DIM;
}

// program_iver[0..2] is in every lite packet regardless of age (see
// UPID_GAME_INFO_LITE_BASE_SIZE), so this works even for a host too old to
// carry the rules summary. It mirrors the release-version half of the check
// net_udp_check_game_info_request() makes when a join is actually attempted
// (net_udp.c) -- a mismatch here means that attempt will fail with the
// "Version mismatch" messagebox, so flag it before the player wastes a
// NAT-punch timeout finding out.
static int nk_ui_version_mismatch(const UDP_netgame_info_lite *g)
{
	return g->program_iver[0] != DXX_VERSION_MAJORi
		|| g->program_iver[1] != DXX_VERSION_MINORi
		|| g->program_iver[2] != DXX_VERSION_MICROi;
}

// "!" drawn in the small HUD font -- there's no separate warning glyph baked
// into it (font3-1.fnt's only chars past ASCII are the menu cursor arrows,
// 0x7f-0x82), so plain punctuation in a loud color is the honest option.
#define NK_UI_WARN_GLYPH "!"

static struct nk_color nk_ui_ping_color(int ms)
{
	if (ms <= 0)
		return NK_UI_UNKNOWN;
	if (ms > 100)
		return NK_UI_BAD;
	if (ms > 70)
		return NK_UI_WARN;
	return NK_UI_GOOD;
}

static void nk_ui_format_ping(char *out, size_t out_size, int ms)
{
	if (ms <= 0)
		snprintf(out, out_size, "--");
	else
		snprintf(out, out_size, "%dms", ms);
}

// Draws straight to the canvas, clipped to the panel so a scrolled-off line
// can't paint over the border.
static void nk_ui_draw_text_at(struct nk_context *ctx, float x, float y, float w, const char *text, struct nk_color color)
{
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_rect clip = nk_window_get_content_region(ctx);
	struct nk_rect r = nk_rect(x, y, w, s_body_font.handle.height);

	nk_unify(&r, &clip, r.x, r.y, r.x + r.w, r.y + r.h);
	if (r.w <= 0.0f || r.h <= 0.0f)
		return;
	nk_push_scissor(canvas, r);
	nk_draw_text(canvas, r, text, (int)strlen(text), &s_body_font.handle, nk_rgba(0, 0, 0, 0), color);
	nk_push_scissor(canvas, clip);
}

static void nk_ui_draw_text_centered(struct nk_context *ctx, struct nk_rect line, const char *text, struct nk_color color)
{
	float w = nk_ui_text_width(&s_body_font, text);

	nk_ui_draw_text_at(ctx, line.x + (line.w - w) * 0.5f, line.y, w + 1.0f, text, color);
}

struct nk_ui_flag
{
	char text[NK_UI_INFO_TEXT_LEN];
	int on;
};

static void nk_ui_set_flag(struct nk_ui_flag *flag, int on, const char *fmt, ...)
{
	va_list args;

	va_start(args, fmt);
	vsnprintf(flag->text, sizeof(flag->text), fmt, args);
	va_end(args);
	flag->on = on;
}

static const char *nk_ui_packet_style_flag(const UDP_netgame_info_lite *g)
{
	if (g->RetroProtocol)
		return "RetroP2P";
	return g->ShortPackets ? "ShortPkt" : "LongPkt";
}

static const char *nk_ui_spawn_style_flag(ubyte style)
{
	switch (style)
	{
		case SPAWN_STYLE_NO_INVUL: return "NoInvul";
		case SPAWN_STYLE_SHORT_INVUL: return "ShortInv";
		case SPAWN_STYLE_LONG_INVUL: return "LongInv";
	}
	return "Preview";
}

// Same grid, names and lit/unlit rules as the in-game pause screen.
static void nk_ui_build_info_flags(const UDP_netgame_info_lite *g, struct nk_ui_flag flags[NK_UI_INFO_FLAG_ROWS][NK_UI_INFO_FLAG_COLS])
{
	static const char *const ammo_style[] = { "AmmoDupl", "AmmoDepl", "AmmoDrop", "AmmoSpaw" };
	const char *ammo = g->GaussAmmoStyle < 4 ? ammo_style[g->GaussAmmoStyle] : "Ammo?";

	nk_ui_set_flag(&flags[0][0], 1, "%s", nk_ui_packet_style_flag(g));
	nk_ui_set_flag(&flags[0][1], 1, "PPS %d", g->PacketsPerSec);
	nk_ui_set_flag(&flags[0][2], 1, "%s", nk_ui_spawn_style_flag(g->SpawnStyle));
	nk_ui_set_flag(&flags[1][0], g->AllowColoredLighting, "ColorLgt");
	nk_ui_set_flag(&flags[1][1], g->BrightPlayers, "BrtShips");
	nk_ui_set_flag(&flags[1][2], g->RespawnConcs, "ConcResp");
	nk_ui_set_flag(&flags[2][0], g->PrimaryDupFactor > 1, "Guns x%d", max(1, (int)g->PrimaryDupFactor));
	nk_ui_set_flag(&flags[2][1], g->SecondaryDupFactor > 1, "Msls x%d", max(1, (int)g->SecondaryDupFactor));
	nk_ui_set_flag(&flags[2][2], g->SecondaryCapFactor > 0, "Mcap %s",
		g->SecondaryCapFactor == 0 ? "ALL" : (g->SecondaryCapFactor == 1 ? "6" : "2"));
	nk_ui_set_flag(&flags[3][0], g->HomingUpdateRate != NK_UI_DEFAULT_HOMING_RATE, "Hom %d", g->HomingUpdateRate);
	nk_ui_set_flag(&flags[3][1], g->RemoteHitSpark, "ConfrSprk");
	nk_ui_set_flag(&flags[3][2], g->AllowCustomModelsTextures, "CustMod");
	nk_ui_set_flag(&flags[4][0], g->ReducedFlash, "ReduFlas");
	nk_ui_set_flag(&flags[4][1], g->GaussAmmoStyle != NK_UI_DEFAULT_AMMO_STYLE, "%s", ammo);
	nk_ui_set_flag(&flags[4][2], g->NewSpawnAlgorithm, "NewSpawn");
	nk_ui_set_flag(&flags[5][0], g->ShowEnemyNames, "EnmNames");
	nk_ui_set_flag(&flags[5][1], g->game_flags & NETGAME_FLAG_SHOW_MAP, "MapShow");
	nk_ui_set_flag(&flags[5][2], g->NoFriendlyFire, "NoFF");
}

// SNG netgame toggles, abbreviated in the same style.
static void nk_ui_build_sng_flags(const UDP_netgame_info_lite *g, struct nk_ui_flag flags[NK_UI_INFO_SNG_ROWS][NK_UI_INFO_FLAG_COLS])
{
	static const struct { uint32_t bit; const char *text; } toggles[NK_UI_INFO_SNG_ROWS * NK_UI_INFO_FLAG_COLS] = {
		{ LITE_SNG_KOTH, "KOTH" },            { LITE_SNG_LMS, "LMS" },               { LITE_SNG_SMALL_SPAWN, "SmlSpawn" },
		{ LITE_SNG_NO_STUN, "NoStun" },       { LITE_SNG_NO_FUSION_FLASH, "NoFsnFl" }, { LITE_SNG_NO_FUSION_SHAKE, "NoFsnShk" },
		{ LITE_SNG_VULCAN_HEAT, "VulcHeat" }, { LITE_SNG_LOW_VULCAN, "LowVulc" },    { LITE_SNG_FAST_DOORS, "FastDoor" },
		{ LITE_SNG_DARK_BLOBS, "DarkBlob" },  { LITE_SNG_QUIET_FAN, "QuietFan" },    { LITE_SNG_ALL_BLUE, "AllBlue" },
		{ LITE_SNG_STATIC_WEAPONS, "StatWpn" }, { LITE_SNG_START_WITH, "StartWth" }, { LITE_SNG_ALT_COLORS, "AltColor" }
	};
	int i;

	for (i = 0; i < NK_UI_INFO_SNG_ROWS * NK_UI_INFO_FLAG_COLS; i++)
		nk_ui_set_flag(&flags[i / NK_UI_INFO_FLAG_COLS][i % NK_UI_INFO_FLAG_COLS],
			(g->SngToggles & toggles[i].bit) != 0, "%s", toggles[i].text);
}

static void nk_ui_build_info_left(const UDP_netgame_info_lite *g, char lines[NK_UI_INFO_LEFT_LINES][NK_UI_INFO_TEXT_LEN * 2])
{
	char host[16], avg[16];
	size_t n = sizeof(lines[0]);
	int i;

	for (i = 0; i < NK_UI_INFO_LEFT_LINES; i++)
		lines[i][0] = '\0';
	nk_ui_format_ping(host, sizeof(host), g->host_ping);
	nk_ui_format_ping(avg, sizeof(avg), g->avg_ping);
	snprintf(lines[0], n, "mode: %s", g->gamemode < MULTI_GAME_TYPE_COUNT ? GMNames[g->gamemode] : "Unknown");
	snprintf(lines[1], n, "skill: %s", MENU_DIFFICULTY_TEXT(g->difficulty));
	snprintf(lines[2], n, "players: %d / %d", g->numconnected, g->max_numplayers);
	snprintf(lines[3], n, "status: %s", nk_ui_game_status_text(g));
	snprintf(lines[4], n, "ping: %s avg: %s", host, avg);
	if (!g->has_rules)
		return;
	snprintf(lines[5], n, "reactor: %d min", g->control_invul_time / F1_0 / 60);
	if (g->PlayTimeAllowed)
		snprintf(lines[6], n, "time: %d min", g->PlayTimeAllowed * 5);
	else
		snprintf(lines[6], n, "time: none");
	if (g->KillGoal)
		snprintf(lines[7], n, "goal: %d kills", g->KillGoal * 10);
	else
		snprintf(lines[7], n, "goal: none");
}

// Letters in show_netplayerinfo()'s order; C (concussion) is always allowed.
static float nk_ui_draw_info_items(struct nk_context *ctx, float x, float y, int allowed)
{
	static const struct { const char *letter; int flag; } items[] = {
		{ "L", NETFLAG_DOLASER }, { "Q", NETFLAG_DOQUAD }, { "V", NETFLAG_DOVULCAN },
		{ "A", NETFLAG_DOVULCANAMMO }, { "S", NETFLAG_DOSPREAD }, { "P", NETFLAG_DOPLASMA },
		{ "F", NETFLAG_DOFUSION }, { "C", 0 }, { "H", NETFLAG_DOHOMING },
		{ "P", NETFLAG_DOPROXIM }, { "S", NETFLAG_DOSMART }, { "M", NETFLAG_DOMEGA },
		{ "C", NETFLAG_DOCLOAK }, { "I", NETFLAG_DOINVUL }
	};
	float step = nk_ui_text_width(&s_body_font, "W") * 1.15f;
	float label_w = nk_ui_text_width(&s_body_font, "Items: ");
	int i;

	nk_ui_draw_text_at(ctx, x, y, label_w, "Items:", NK_UI_FLAG_ON);
	x += label_w;
	for (i = 0; i < (int)(sizeof(items) / sizeof(items[0])); i++)
	{
		int on = !items[i].flag || (allowed & items[i].flag);

		nk_ui_draw_text_at(ctx, x, y, step, items[i].letter, on ? NK_UI_FLAG_ON : NK_UI_FLAG_OFF);
		x += step;
	}
	return label_w + step * i;
}

static float nk_ui_widest_flag(struct nk_ui_flag (*flags)[NK_UI_INFO_FLAG_COLS], int rows)
{
	float widest = 0.0f;
	int r, c;

	for (r = 0; r < rows; r++)
		for (c = 0; c < NK_UI_INFO_FLAG_COLS; c++)
			widest = max(widest, nk_ui_text_width(&s_body_font, flags[r][c].text));
	return widest;
}

static float nk_ui_widest_line(char lines[NK_UI_INFO_LEFT_LINES][NK_UI_INFO_TEXT_LEN * 2])
{
	float widest = 0.0f;
	int i;

	for (i = 0; i < NK_UI_INFO_LEFT_LINES; i++)
		widest = max(widest, nk_ui_text_width(&s_body_font, lines[i]));
	return widest;
}

static void nk_ui_draw_flag_grid(struct nk_context *ctx, float x0, float y, float line_h, float flag_w,
	struct nk_ui_flag (*flags)[NK_UI_INFO_FLAG_COLS], int rows)
{
	int r, c;

	for (r = 0; r < rows; r++, y += line_h)
		for (c = 0; c < NK_UI_INFO_FLAG_COLS; c++)
			nk_ui_draw_text_at(ctx, x0 + flag_w * c, y, flag_w, flags[r][c].text,
				flags[r][c].on ? NK_UI_FLAG_ON : NK_UI_FLAG_OFF);
}

static void nk_ui_draw_info_head(struct nk_context *ctx, struct nk_rect sheet, float line_h, const UDP_netgame_info_lite *g)
{
	struct nk_rect line = nk_rect(sheet.x, sheet.y, sheet.w, line_h);
	char mission[NK_UI_INFO_TEXT_LEN * 2];

	nk_ui_draw_text_centered(ctx, line, g->game_name, NK_UI_ACCENT_BRIGHT);
	line.y += line_h;
	snprintf(mission, sizeof(mission), "%s - lvl: %d", g->mission_title, g->levelnum);
	nk_ui_draw_text_centered(ctx, line, mission, NK_UI_FLAG_ON);
	line.y += line_h;
	// The 3rd reserved head line is otherwise blank spacing -- use it here.
	if (nk_ui_version_mismatch(g))
	{
		char warn[NK_UI_INFO_TEXT_LEN * 2];

		snprintf(warn, sizeof(warn), NK_UI_WARN_GLYPH " version mismatch: host %d.%d.%d, you %d.%d.%d " NK_UI_WARN_GLYPH,
			g->program_iver[0], g->program_iver[1], g->program_iver[2],
			DXX_VERSION_MAJORi, DXX_VERSION_MINORi, DXX_VERSION_MICROi);
		nk_ui_draw_text_centered(ctx, line, warn, NK_UI_BAD);
	}
}

// Compact rules sheet modelled on the in-game pause overlay: game name and
// mission centred, facts down the left, a grid of lit/unlit flags right.
static void nk_ui_draw_info_sheet(struct nk_context *ctx, const UDP_netgame_info_lite *g)
{
	struct nk_ui_flag flags[NK_UI_INFO_FLAG_ROWS][NK_UI_INFO_FLAG_COLS];
	struct nk_ui_flag sng[NK_UI_INFO_SNG_ROWS][NK_UI_INFO_FLAG_COLS];
	char left[NK_UI_INFO_LEFT_LINES][NK_UI_INFO_TEXT_LEN * 2];
	float line_h = s_body_font.handle.height * NK_UI_INFO_LINE_SPACING;
	float gap = nk_ui_text_width(&s_body_font, "  ");
	int body_lines = g->has_rules ? NK_UI_INFO_BODY_LINES : NK_UI_INFO_LEFT_LINES;
	float left_w, flag_w, items_w, grid_x, y;
	struct nk_rect sheet;
	int i;

	nk_ui_build_info_left(g, left);
	nk_ui_build_info_flags(g, flags);
	nk_ui_build_sng_flags(g, sng);
	left_w = nk_ui_widest_line(left) + gap;
	flag_w = max(nk_ui_widest_flag(flags, NK_UI_INFO_FLAG_ROWS), nk_ui_widest_flag(sng, NK_UI_INFO_SNG_ROWS)) + gap;

	nk_layout_row_dynamic(ctx, line_h * (NK_UI_INFO_HEAD_LINES + body_lines), 1);
	sheet = nk_widget_bounds(ctx);
	nk_label(ctx, "", NK_TEXT_LEFT);

	nk_ui_draw_info_head(ctx, sheet, line_h, g);
	y = sheet.y + line_h * NK_UI_INFO_HEAD_LINES;
	for (i = 0; i < NK_UI_INFO_LEFT_LINES; i++)
		nk_ui_draw_text_at(ctx, sheet.x, y + line_h * i, left_w, left[i], nk_rgb(255, 255, 255));

	if (!g->has_rules)
	{
		nk_ui_draw_text_at(ctx, sheet.x + left_w, y, sheet.w - left_w, "rules n/a", NK_UI_FLAG_OFF);
		nk_ui_draw_text_at(ctx, sheet.x + left_w, y + line_h, sheet.w - left_w, "(older host)", NK_UI_FLAG_OFF);
		return;
	}

	// A narrow screen caps the panel width; squeeze the grid rather than clip it.
	if (left_w + flag_w * NK_UI_INFO_FLAG_COLS > sheet.w)
		flag_w = (sheet.w - left_w) / NK_UI_INFO_FLAG_COLS;
	grid_x = sheet.x + left_w;
	nk_ui_draw_flag_grid(ctx, grid_x, y, line_h, flag_w, flags, NK_UI_INFO_FLAG_ROWS);
	items_w = nk_ui_draw_info_items(ctx, grid_x, y + line_h * NK_UI_INFO_FLAG_ROWS, g->AllowedItems);

	y += line_h * (NK_UI_INFO_LEFT_LINES + 1);
	nk_ui_draw_text_at(ctx, sheet.x, y, left_w, "sng:", NK_UI_ACCENT_BRIGHT);
	nk_ui_draw_flag_grid(ctx, grid_x, y, line_h, flag_w, sng, NK_UI_INFO_SNG_ROWS);

	if (s_widest_label < left_w + max(flag_w * NK_UI_INFO_FLAG_COLS, items_w))
		s_widest_label = left_w + max(flag_w * NK_UI_INFO_FLAG_COLS, items_w);
}

static void nk_ui_build_join_info(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;

	nk_ui_draw_info_sheet(ctx, &s_join_info_snapshot);

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 2);
	if (nk_button_label(ctx, "Join"))
	{
		s_join_info_requested = 1;
		*running = 0;
	}
	if (nk_button_label(ctx, "Back") || nk_ui_take_enter())
		*running = 0;
}

static void nk_ui_join_info(void)
{
	int running = 1;

	nk_ui_init_once();
	while (running)
	{
		if (!nk_ui_frame("Game Info", nk_vec2(0.5f, 0.6f), nk_ui_build_join_info, &running))
			break;
	}
}

struct nk_ui_browse_state
{
	int running;
};

// The join in progress, if any -- owned by nk_ui_join_progress()'s own
// deferred screen, not by nk_ui_build_browse(). net_udp_game_connect() can
// pop a legacy nm_messagebox() (version mismatch, no response, ...), which
// is itself drawn as a nested Nuklear frame; running that mid-build here
// would call nk_clear() on the still-open "Join Game" panel and freeze the
// game, exactly the hazard nk_ui_defer() exists to avoid. So the whole
// connect state machine gets its own screen, deferred the same way the
// Info popup is.
static direct_join s_active_join;
static int s_join_finished;
static int s_join_succeeded;

enum
{
	NK_UI_BROWSE_NAME,
	NK_UI_BROWSE_MODE,
	NK_UI_BROWSE_PLAYERS,
	NK_UI_BROWSE_MISSION,
	NK_UI_BROWSE_LEVEL,
	NK_UI_BROWSE_STATUS,
	NK_UI_BROWSE_PING,
	NK_UI_BROWSE_AVG,
	NK_UI_BROWSE_COLS
};

// Fractions of the clickable row; the Info button sits outside it.
static const float s_browse_col_w[NK_UI_BROWSE_COLS] = { 0.25f, 0.12f, 0.09f, 0.21f, 0.06f, 0.11f, 0.08f, 0.08f };
static const char *const s_browse_heads[NK_UI_BROWSE_COLS] = { "Game", "Mode", "Players", "Mission", "Lvl", "Status", "Ping", "Avg" };
#define NK_UI_BROWSE_ROW_FRAC  0.92f
#define NK_UI_BROWSE_INFO_FRAC 0.08f
#define NK_UI_BROWSE_RULE_DIVISOR 12
#define NK_UI_BROWSE_CELL_PAD_ROWS 0.3f

struct nk_ui_browse_cells
{
	char text[NK_UI_BROWSE_COLS][NK_UI_INFO_TEXT_LEN * 2];
	struct nk_color color[NK_UI_BROWSE_COLS];
};

static void nk_ui_draw_browse_cells(struct nk_context *ctx, struct nk_rect row, const struct nk_ui_browse_cells *cells)
{
	float pad = s_row_h * NK_UI_BROWSE_CELL_PAD_ROWS;
	float y = row.y + (row.h - s_body_font.handle.height) * 0.5f;
	float x = row.x;
	int col;

	for (col = 0; col < NK_UI_BROWSE_COLS; col++)
	{
		float w = row.w * s_browse_col_w[col];

		nk_ui_draw_text_at(ctx, x + pad, y, w - pad, cells->text[col], cells->color[col]);
		x += w;
	}
}

static void nk_ui_browse_row_begin(struct nk_context *ctx)
{
	nk_layout_row_begin(ctx, NK_DYNAMIC, (float)NK_UI_ROW_HEIGHT, 2);
	nk_layout_row_push(ctx, NK_UI_BROWSE_ROW_FRAC);
}

static void nk_ui_browse_header(struct nk_context *ctx)
{
	struct nk_ui_browse_cells cells;
	struct nk_rect row, rule;
	int col;

	for (col = 0; col < NK_UI_BROWSE_COLS; col++)
	{
		snprintf(cells.text[col], sizeof(cells.text[col]), "%s", s_browse_heads[col]);
		cells.color[col] = NK_UI_ACCENT_BRIGHT;
	}

	nk_ui_browse_row_begin(ctx);
	row = nk_widget_bounds(ctx);
	nk_label(ctx, "", NK_TEXT_LEFT);
	nk_layout_row_push(ctx, NK_UI_BROWSE_INFO_FRAC);
	nk_spacing(ctx, 1);
	nk_layout_row_end(ctx);
	nk_ui_draw_browse_cells(ctx, row, &cells);

	nk_layout_row_dynamic(ctx, (float)max(1, NK_UI_ROW_HEIGHT / NK_UI_BROWSE_RULE_DIVISOR), 1);
	rule = nk_widget_bounds(ctx);
	nk_spacing(ctx, 1);
	nk_fill_rect(nk_window_get_canvas(ctx), rule, 0, NK_UI_ACCENT_DIM);
}

// Two-player anarchy is how duels are hosted; the netgame itself is still anarchy.
static const char *nk_ui_browse_mode_name(const UDP_netgame_info_lite *g)
{
	if (g->gamemode == NETGAME_ANARCHY && g->max_numplayers == 2)
		return "1v1";
	if (g->gamemode >= MULTI_GAME_TYPE_COUNT)
		return "?";
	return GMNamesShrt[g->gamemode];
}

static void nk_ui_browse_row_cells(const UDP_netgame_info_lite *g, int hovered, struct nk_color text, struct nk_ui_browse_cells *cells)
{
	size_t n = sizeof(cells->text[0]);
	int col;

	for (col = 0; col < NK_UI_BROWSE_COLS; col++)
		cells->color[col] = text;

	snprintf(cells->text[NK_UI_BROWSE_NAME], n, "%s%s", nk_ui_version_mismatch(g) ? NK_UI_WARN_GLYPH " " : "", g->game_name);
	snprintf(cells->text[NK_UI_BROWSE_MODE], n, "%s", nk_ui_browse_mode_name(g));
	snprintf(cells->text[NK_UI_BROWSE_PLAYERS], n, "%d/%d", g->numconnected, g->max_numplayers);
	snprintf(cells->text[NK_UI_BROWSE_MISSION], n, "%s", g->mission_title);
	snprintf(cells->text[NK_UI_BROWSE_LEVEL], n, "%d", g->levelnum);
	snprintf(cells->text[NK_UI_BROWSE_STATUS], n, "%s", nk_ui_game_status_text(g));
	nk_ui_format_ping(cells->text[NK_UI_BROWSE_PING], n, g->host_ping);
	nk_ui_format_ping(cells->text[NK_UI_BROWSE_AVG], n, g->avg_ping);

	if (nk_ui_version_mismatch(g))
		cells->color[NK_UI_BROWSE_NAME] = NK_UI_BAD;
	else
		cells->color[NK_UI_BROWSE_NAME] = hovered ? NK_UI_ACCENT_BRIGHT : nk_rgb(255, 255, 255);
	if (g->numconnected >= g->max_numplayers)
		cells->color[NK_UI_BROWSE_PLAYERS] = NK_UI_WARN;
	cells->color[NK_UI_BROWSE_STATUS] = nk_ui_game_status_color(g);
	cells->color[NK_UI_BROWSE_PING] = nk_ui_ping_color(g->host_ping);
	cells->color[NK_UI_BROWSE_AVG] = nk_ui_ping_color(g->avg_ping);
}

static void nk_ui_build_join_progress(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;

	// Keeps the connect state machine moving every frame, exactly like
	// net_udp_list_join_poll()'s EVENT_IDLE case -- but in its own frame,
	// so any messagebox it pops gets its own nk_begin()/nk_end() too.
	if (net_udp_game_connect(&s_active_join))
	{
		s_join_succeeded = 1;
		s_join_finished = 1;
		*running = 0;
		return;
	}
	if (!s_active_join.connecting)
	{
		s_join_succeeded = 0;
		s_join_finished = 1; // gave up -- net_udp_game_connect() already said why
		*running = 0;
		return;
	}

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_label(ctx, "Connecting...", NK_TEXT_LEFT);
	if (nk_button_label(ctx, "Cancel"))
	{
		s_active_join.connecting = 0;
		s_join_succeeded = 0;
		s_join_finished = 1;
		*running = 0;
	}
}

static void nk_ui_join_progress(void)
{
	int running = 1;

	nk_ui_init_once();
	while (running)
	{
		if (!nk_ui_frame("Join Game", nk_vec2(0.4f, 0.25f), nk_ui_build_join_progress, &running))
			break;
	}
}

static void nk_ui_browse_start_join(int list_index)
{
	memset(&s_active_join, 0, sizeof(s_active_join));
	net_udp_nk_begin_join(&s_active_join, list_index);
	s_join_finished = 0;
	nk_ui_defer(nk_ui_join_progress);
}

// The list may have reshuffled while the info screen was up.
static int nk_ui_find_game(const UDP_netgame_info_lite *wanted)
{
	int i;

	for (i = 0; i < num_active_udp_games; i++)
		if (Active_udp_games[i].GameID == wanted->GameID && !d_stricmp(Active_udp_games[i].game_name, wanted->game_name))
			return i;
	return -1;
}

static void nk_ui_browse_game_row(struct nk_context *ctx, int list_index)
{
	UDP_netgame_info_lite *g = &Active_udp_games[list_index];
	struct nk_ui_browse_cells cells;
	struct nk_rect row;
	int hovered;

	nk_ui_browse_row_begin(ctx);
	row = nk_widget_bounds(ctx);
	hovered = nk_input_is_mouse_hovering_rect(&ctx->input, row);
	if (nk_button_label(ctx, ""))
		nk_ui_browse_start_join(list_index);
	nk_ui_browse_row_cells(g, hovered, ctx->style.text.color, &cells);
	nk_ui_draw_browse_cells(ctx, row, &cells);

	nk_layout_row_push(ctx, NK_UI_BROWSE_INFO_FRAC);
	if (nk_button_label(ctx, "Info"))
	{
		s_join_info_snapshot = *g;
		nk_ui_defer(nk_ui_join_info);
	}
	nk_layout_row_end(ctx);
}

static void nk_ui_browse_empty_line(struct nk_context *ctx)
{
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_style_push_color(ctx, &ctx->style.text.color, NK_UI_ACCENT_DIM);
	nk_label(ctx, "No games found yet -- Refresh, or wait for LAN/tracker replies.", NK_TEXT_LEFT);
	nk_style_pop_color(ctx);
}

static void nk_ui_build_browse(struct nk_context *ctx, void *userdata)
{
	struct nk_ui_browse_state *st = (struct nk_ui_browse_state *)userdata;
	int i;

	if (s_join_finished)
	{
		s_join_finished = 0;
		if (s_join_succeeded)
		{
			st->running = 0;
			return;
		}
	}

	net_udp_listen();

	if (s_join_info_requested)
	{
		s_join_info_requested = 0;
		i = nk_ui_find_game(&s_join_info_snapshot);
		if (i >= 0)
			nk_ui_browse_start_join(i);
	}

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 2);
	if (nk_button_label(ctx, "Back"))
		st->running = 0;
	if (nk_button_label(ctx, "Refresh"))
		net_udp_nk_browse_refresh();

	if (num_active_udp_games == 0)
	{
		nk_ui_browse_empty_line(ctx);
		return;
	}

	nk_ui_browse_header(ctx);
	for (i = 0; i < num_active_udp_games; i++)
		nk_ui_browse_game_row(ctx, i);
}

void nk_ui_join_game(void)
{
	struct nk_ui_browse_state st;

	nk_ui_init_once();
	event_toggle_focus(0); // see nk_ui_hosting_setup() -- same reason, same call, needed here too since this is reached directly from the main menu

	memset(&st, 0, sizeof(st));
	st.running = 1;

	if (!net_udp_nk_browse_begin())
		return;

	while (st.running)
	{
		if (!nk_ui_frame("Join Game", nk_vec2(0.85f, 0.85f), nk_ui_build_browse, &st))
			break;
	}

	net_udp_nk_browse_end();
}

// ==============================
// Generic newmenu renderer -- draws any newmenu_item array as a Nuklear
// panel, so every legacy menu can opt in without rewriting its item setup
// or its EVENT_NEWMENU_* handler. See newmenu_draw_nk() in newmenu.c.
// ==============================

static int s_menus_open = 0;

// The click that opened a menu is still in Nuklear's input state when the new
// menu first draws, so it lands on whatever the new menu has under the cursor.
// Buttons are hidden from the new menu until that click has fully finished.
static int s_swallow_click = 0;

void nk_ui_menu_opened(void)
{
	s_menus_open++;
	s_swallow_click = 1;
}

static int nk_ui_click_in_progress(void)
{
	int b;

	for (b = 0; b < NK_BUTTON_MAX; b++)
		if (s_ctx->input.mouse.buttons[b].down || s_ctx->input.mouse.buttons[b].clicked)
			return 1;
	return 0;
}

// Hides mouse buttons from the frame being built; returns 1 when it did, and
// the caller then puts `saved` back into the context.
static int nk_ui_swallow_click(struct nk_input *saved)
{
	if (!s_swallow_click)
		return 0;
	if (!nk_ui_click_in_progress())
	{
		s_swallow_click = 0;
		return 0;
	}
	*saved = s_ctx->input;
	memset(s_ctx->input.mouse.buttons, 0, sizeof(s_ctx->input.mouse.buttons));
	return 1;
}

void nk_ui_menu_closed(void)
{
	if (s_menus_open > 0)
		s_menus_open--;
}

int nk_ui_menus_open(void)
{
	return s_menus_open > 0 && s_initialized;
}

void nk_ui_input_begin(void)
{
	nk_input_begin(s_ctx);
	s_wheel_steps = 0;
	s_arrow_steps = 0;
}

void nk_ui_input_end(void)
{
	nk_input_end(s_ctx);
	s_escape_pressed = 0;
	s_enter_pressed = 0;
}

void nk_ui_feed_event(SDL_Event *evt)
{
	nk_ui_handle_event(evt);
}

void nk_ui_pad_scroll(int steps)
{
	s_wheel_steps += steps;
}

void nk_ui_select_radio(newmenu_item *items, int nitems, int chosen)
{
	int i;

	for (i = 0; i < nitems; i++)
	{
		if (items[i].type == NM_TYPE_RADIO && items[i].group == items[chosen].group)
			items[i].value = (i == chosen);
	}
}

#define NK_UI_OFFSCREEN -10000.0f

// NK_WINDOW_NO_INPUT doesn't stop widgets reacting, so a panel that must be
// inert gets a blank input state for its frame. Without this a click that
// opened a nested screen re-fired the button underneath it on the nested
// screen's first redraw, recursing until the stack ran out.
// Only the front menu is shown. A panel underneath must still be built every
// frame -- nk_clear() frees any window that was not -- so it keeps its scroll
// and folded sections by being built off the edge of the screen instead.
static struct nk_rect nk_ui_hide_if_muted(struct nk_rect bounds, int muted)
{
	if (muted)
		bounds.y = NK_UI_OFFSCREEN;
	return bounds;
}

static struct nk_input nk_ui_mute_input(void)
{
	struct nk_input saved = s_ctx->input;

	memset(&s_ctx->input, 0, sizeof(s_ctx->input));
	s_ctx->input.mouse.pos = nk_vec2(NK_UI_OFFSCREEN, NK_UI_OFFSCREEN);
	s_ctx->input.mouse.prev = s_ctx->input.mouse.pos;
	return saved;
}

#define NK_UI_HEADING_MAX_LEN 40

// A subtitle short enough for one line doubles as the title bar text when the
// menu has no title (e.g. "Options"); longer text is a message body.
static int nk_ui_subtitle_is_heading(const char *title, const char *subtitle)
{
	return !title && subtitle && !strchr(subtitle, '\n') && strlen(subtitle) <= NK_UI_HEADING_MAX_LEN;
}

// Copies into `out` the longest prefix of `text` that fits `avail` pixels,
// breaking at a space where one is available, and returns where the next
// line starts (NULL once the text is exhausted).
static const char *nk_ui_wrap_next(const struct nk_ui_font *font, const char *text, float avail, char *out, size_t out_size)
{
	const char *newline = strchr(text, '\n');
	const char *limit = newline ? newline : text + strlen(text);
	const char *fit = text, *space = NULL, *c;
	float width = 0.0f;

	for (c = text; c < limit; c++)
	{
		width += nk_ui_font_text_width(nk_handle_ptr((void *)font), 0.0f, c, 1);
		if (width > avail && fit > text)
			break;
		if (*c == ' ')
			space = c;
		fit = c + 1;
	}
	if (c < limit && space)
		fit = space;
	snprintf(out, out_size, "%.*s", (int)(fit - text), text);

	while (*fit == ' ')
		fit++;
	if (fit < limit)
		return fit;
	return newline ? newline + 1 : NULL;
}

static int nk_ui_count_wrapped(const struct nk_ui_font *font, const char *text, float avail)
{
	char line[NM_MAX_TEXT_LEN + 1];
	int lines = 0;

	while (text && *text)
	{
		text = nk_ui_wrap_next(font, text, avail, line, sizeof(line));
		lines++;
	}
	return lines ? lines : 1;
}

static void nk_ui_wrapped_label(struct nk_context *ctx, const char *text, float avail, nk_flags align)
{
	char line[NM_MAX_TEXT_LEN + 1];

	while (text && *text)
	{
		text = nk_ui_wrap_next(&s_body_font, text, avail, line, sizeof(line));
		nk_label(ctx, line, align);
	}
}

static void nk_ui_message_lines(struct nk_context *ctx, const char *text)
{
	nk_ui_wrapped_label(ctx, text, nk_window_get_content_region(ctx).w, NK_TEXT_CENTERED);
}

// A panel title too wide for the title bar is wrapped into the panel
// instead, and keeps the heading font and colour while it is there.
static void nk_ui_title_lines(struct nk_context *ctx, const char *text)
{
	const struct nk_ui_font *font = s_head_font.ready ? &s_head_font : &s_body_font;
	float avail = nk_window_get_content_region(ctx).w;
	char line[NM_MAX_TEXT_LEN + 1];

	if (s_head_font.ready)
		nk_style_push_font(ctx, &s_head_font.handle);
	nk_style_push_color(ctx, &ctx->style.text.color, NK_UI_TITLE_TEXT);
	while (text && *text)
	{
		text = nk_ui_wrap_next(font, text, avail, line, sizeof(line));
		nk_label(ctx, line, NK_TEXT_CENTERED);
	}
	nk_style_pop_color(ctx);
	if (s_head_font.ready)
		nk_style_pop_font(ctx);
}

#define NK_UI_MAX_COLUMNS 12
#define NK_UI_CELL_GAP_ROWS 0.6f
// How far a reference row's description leans toward the accent, of 256.
#define NK_UI_REFERENCE_TINT 90

// Column layout for the table screens (netgame browser, mission browser),
// whose rows are tab separated. Measured from every row each frame so the
// columns line up and each is only as wide as its widest cell needs.
static float s_col_w[NK_UI_MAX_COLUMNS];
static int s_col_count;

// Copies one tab-separated cell into `out`, dropping the colour-escape
// control bytes the browsers embed, and returns the next cell (or NULL).
static const char *nk_ui_cell(const char *text, char *out, size_t out_size)
{
	size_t len = 0;

	for (; *text && *text != '\t'; text++)
		if ((unsigned char)*text >= ' ' && len + 1 < out_size)
			out[len++] = *text;
	out[len] = '\0';
	return *text == '\t' ? text + 1 : NULL;
}

// Natural width of each column across every table row; returns their total.
static float nk_ui_measure_table(const newmenu_item *items, int nitems)
{
	char cell[NM_MAX_TEXT_LEN + 1];
	float gap = s_row_h * NK_UI_CELL_GAP_ROWS;
	float total = 0.0f;
	int i, col;

	memset(s_col_w, 0, sizeof(s_col_w));
	s_col_count = 0;
	for (i = 0; i < nitems; i++)
	{
		const char *rest = items[i].text;

		if (!rest || !strchr(rest, '\t'))
			continue;
		for (col = 0; rest && col < NK_UI_MAX_COLUMNS; col++)
		{
			float width;

			rest = nk_ui_cell(rest, cell, sizeof(cell));
			width = nk_ui_text_width(&s_body_font, cell) + gap;
			if (width > s_col_w[col])
				s_col_w[col] = width;
			if (col >= s_col_count)
				s_col_count = col + 1;
		}
	}
	for (col = 0; col < s_col_count; col++)
		total += s_col_w[col];
	return total;
}

// Shrinks the columns to fit `avail`, or gives the slack to the widest one.
static void nk_ui_fit_table(float avail)
{
	float total = 0.0f;
	int col, widest = 0;

	if (!s_col_count)
		return;
	for (col = 0; col < s_col_count; col++)
	{
		total += s_col_w[col];
		if (s_col_w[col] > s_col_w[widest])
			widest = col;
	}
	if (total > avail && total > 0.0f)
	{
		for (col = 0; col < s_col_count; col++)
			s_col_w[col] *= avail / total;
	}
	else
		s_col_w[widest] += avail - total;
}

// One table row: a single full-width hit target with its cells drawn at the
// shared column positions, so rows align no matter how wide a field is.
static int nk_ui_table_row(struct nk_context *ctx, const char *text, int is_button)
{
	struct nk_rect bounds = nk_widget_bounds(ctx);
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_rect clip = nk_window_get_content_region(ctx);
	struct nk_color color = ctx->style.text.color;
	struct nk_color first_col = color;
	char cell[NM_MAX_TEXT_LEN + 1];
	const char *rest = text;
	float pad = s_row_h * NK_UI_CELL_GAP_ROWS * 0.5f;
	float x = bounds.x;
	// A row with no tab is not a table row: it gets the whole width rather
	// than column 0's, which the header may well have measured as empty.
	int plain = !strchr(text, '\t');
	int clicked = 0, col;

	if (is_button)
	{
		clicked = nk_button_label(ctx, "");
		if (nk_input_is_mouse_hovering_rect(&ctx->input, bounds))
			color = NK_UI_ACCENT_BRIGHT;
	}
	else
	{
		// A reference row reads as "key -> what it does". The key takes the
		// base accent, a step below the brighter heading above it, and the
		// description is washed toward the accent rather than left plain
		// grey, so the three levels stay apart without shouting.
		nk_label(ctx, "", NK_TEXT_LEFT);
		first_col = NK_UI_ACCENT;
		color = nk_ui_mix(color, NK_UI_ACCENT, NK_UI_REFERENCE_TINT);
	}

	for (col = 0; rest && col < s_col_count; col++)
	{
		struct nk_rect cell_rect;

		rest = nk_ui_cell(rest, cell, sizeof(cell));
		cell_rect = nk_rect(x + pad, bounds.y + (bounds.h - s_body_font.handle.height) * 0.5f,
			(plain ? bounds.w : s_col_w[col]) - pad, s_body_font.handle.height);
		x += s_col_w[col];
		if (!cell[0])
			continue;
		// Drawing straight to the canvas bypasses the panel's own clipping, so
		// a row scrolled past the edge would still paint over the border.
		nk_unify(&cell_rect, &clip, cell_rect.x, cell_rect.y,
			cell_rect.x + cell_rect.w, cell_rect.y + cell_rect.h);
		if (cell_rect.w <= 0.0f || cell_rect.h <= 0.0f)
			continue;
		nk_push_scissor(canvas, cell_rect);
		nk_draw_text(canvas, cell_rect, cell, (int)strlen(cell), &s_body_font.handle, nk_rgba(0, 0, 0, 0),
			col ? color : first_col);
	}
	nk_push_scissor(canvas, clip);
	return clicked;
}

#define NK_UI_COMBO_MIN_OPTIONS 3

// One bit per section heading: set means that heading's items are hidden.
// Owned by the menu the same way.
static unsigned int *s_collapsed;
// Panel and item the view was last scrolled to, so arrow steps stay followed.
static const void *s_reveal_id;
static int s_reveal_citem = -1;

#define NK_UI_MAX_SECTIONS 32

static unsigned int nk_ui_collapsed_mask(void)
{
	return s_collapsed ? *s_collapsed : 0u;
}

static int nk_ui_is_heading(const char *text);

// A heading row is an all-caps text row with no tab in it. The tab matters:
// a table's own header row ("NAME\tMISSION\t...") is also all caps, and
// treating that as a heading would fold the whole list away.
static int nk_ui_is_section_head(const newmenu_item *item)
{
	return item->type == NM_TYPE_TEXT && item->text && item->text[0]
		&& !strchr(item->text, '\t') && nk_ui_is_heading(item->text);
}

// Set by newmenu.c around the menus whose headings are plain labels.
static int s_fixed_sections = 0;

// SNG: a set of menus shown as one, a page strip across the top
static struct
{
	const char *title;
	const char *const *names;
	int count, active, picked;
} s_pages = { NULL, NULL, 0, 0, -1 };

void nk_ui_set_pages(const char *title, const char *const *names, int count, int active)
{
	s_pages.title = title;
	s_pages.names = names;
	s_pages.count = count;
	s_pages.active = active;
}

// a text field on the front panel is taking keys
int nk_ui_text_focused(void)
{
	return s_ctx && s_ctx->active && s_ctx->active->edit.active;
}

int nk_ui_take_page_pick(void)
{
	int picked = s_pages.picked;

	s_pages.picked = -1;
	return picked;
}

#define NK_UI_MORE_TEXT		"Scroll down for more"
#define NK_UI_MORE_BOUNCE_MS	900
#define NK_UI_MORE_BOUNCE_FRAC	0.15f

static int nk_ui_has_more_below(struct nk_context *ctx)
{
	struct nk_panel *layout = ctx->current->layout;

	return layout->at_y + layout->row.height - (float)*layout->offset_y > layout->clip.y + layout->clip.h + NK_UI_MORE_SLACK;
}

// bouncing "scroll down for more" and a down arrow, centred in `area`
static void nk_ui_draw_more(struct nk_context *ctx, struct nk_rect area, int fill)
{
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	const struct nk_user_font *font = ctx->style.font;
	struct nk_color fg = NK_UI_ACCENT_BRIGHT, bg = ctx->style.window.fixed_background.data.color;
	float phase, bounce, text_w, x, y, arrow;

	phase = (float)(SDL_GetTicks() % NK_UI_MORE_BOUNCE_MS) / NK_UI_MORE_BOUNCE_MS;
	bounce = -NK_ABS(sinf(phase * 3.14159265f)) * area.h * NK_UI_MORE_BOUNCE_FRAC;
	text_w = font->width(font->userdata, font->height, NK_UI_MORE_TEXT, (int)strlen(NK_UI_MORE_TEXT));
	arrow = font->height * 0.6f;
	x = area.x + (area.w - text_w - arrow * 2) * 0.5f;
	y = area.y + (area.h - font->height) * 0.5f + bounce;
	bg.a = 230;
	if (fill)
		nk_fill_rect(canvas, area, 0.0f, bg);
	nk_draw_text(canvas, nk_rect(x, y, text_w, font->height), NK_UI_MORE_TEXT, (int)strlen(NK_UI_MORE_TEXT), font, bg, fg);
	x += text_w + arrow;
	y += (font->height - arrow) * 0.5f;
	nk_fill_triangle(canvas, x, y, x + arrow, y, x + arrow * 0.5f, y + arrow, fg);
}

// SNG: a scrolling panel says so in its footer, left of the size grip
static void nk_ui_more_below(struct nk_context *ctx)
{
	struct nk_panel *layout;
	struct nk_rect footer;

	if (!ctx->current)
		return;		// a nested messagebox ended this frame's window
	layout = ctx->current->layout;
	footer = nk_rect(layout->bounds.x, layout->bounds.y + layout->bounds.h,
		layout->bounds.w - s_row_h, layout->footer_height);
	nk_ui_note_overflow(ctx);
	if (!nk_ui_has_footer(ctx) || !nk_ui_has_more_below(ctx))
		return;
	nk_push_scissor(nk_window_get_canvas(ctx), nk_rect(-8192.0f, -8192.0f, 16384.0f, 16384.0f));
	nk_ui_draw_more(ctx, footer, 0);
}

// The tabbed panes keep a line of their own under them for the hint.
enum { PAD_STYLE_KEYS, PAD_STYLE_XBOX, PAD_STYLE_PLAYSTATION };
enum { GLYPH_ACCEPT, GLYPH_BACK, GLYPH_TABS };

// what the footer's button glyphs should look like: the first pad's family
static int nk_ui_pad_style(void)
{
	const char *name;

	if (GameArg.CtlNoJoystick || SDL_NumJoysticks() < 1 || !(name = SDL_JoystickName(0)))
		return PAD_STYLE_KEYS;
	if (strstr(name, "PS") || strstr(name, "Sony") || strstr(name, "DualSense") || strstr(name, "DualShock") ||
		strstr(name, "Wireless Controller"))
		return PAD_STYLE_PLAYSTATION;
	return PAD_STYLE_XBOX;
}

static void nk_ui_glyph_text(struct nk_command_buffer *canvas, const struct nk_user_font *font, struct nk_rect r, const char *text, struct nk_color fg)
{
	float w = font->width(font->userdata, font->height, text, nk_strlen(text));

	nk_draw_text(canvas, nk_rect(r.x + (r.w - w) * 0.5f, r.y + (r.h - font->height) * 0.5f, w, font->height),
		text, nk_strlen(text), font, nk_rgba(0, 0, 0, 0), fg);
}

// a face button: Xbox letters on their colours, PlayStation shapes
static void nk_ui_face_glyph(struct nk_command_buffer *canvas, const struct nk_user_font *font, struct nk_rect r, int style, int glyph)
{
	float in = r.w * 0.28f;

	if (style == PAD_STYLE_XBOX)
	{
		nk_fill_circle(canvas, r, glyph == GLYPH_ACCEPT ? nk_rgba(70, 170, 70, 255) : nk_rgba(200, 60, 55, 255));
		nk_ui_glyph_text(canvas, font, r, glyph == GLYPH_ACCEPT ? "A" : "B", nk_rgba(255, 255, 255, 255));
		return;
	}
	nk_fill_circle(canvas, r, nk_rgba(30, 32, 38, 255));
	if (glyph == GLYPH_ACCEPT)
	{
		nk_stroke_line(canvas, r.x + in, r.y + in, r.x + r.w - in, r.y + r.h - in, 2.0f, nk_rgba(110, 150, 230, 255));
		nk_stroke_line(canvas, r.x + r.w - in, r.y + in, r.x + in, r.y + r.h - in, 2.0f, nk_rgba(110, 150, 230, 255));
	}
	else
		nk_stroke_circle(canvas, nk_rect(r.x + in * 0.8f, r.y + in * 0.8f, r.w - in * 1.6f, r.h - in * 1.6f), 2.0f, nk_rgba(230, 90, 100, 255));
}

// a keycap or shoulder button: text in a rounded outline
static float nk_ui_cap_glyph(struct nk_command_buffer *canvas, const struct nk_user_font *font, float x, float y, float h, const char *text)
{
	float w = font->width(font->userdata, font->height, text, nk_strlen(text)) + h * 0.6f;
	struct nk_rect r = nk_rect(x, y, w, h);

	nk_fill_rect(canvas, r, h * 0.3f, nk_rgba(30, 32, 38, 255));
	nk_stroke_rect(canvas, r, h * 0.3f, 1.0f, nk_ui_shade(110));
	nk_ui_glyph_text(canvas, font, r, text, nk_rgba(230, 230, 230, 255));
	return w;
}

// one "glyph  label" pair of the footer; returns where the next one starts
static float nk_ui_legend_item(struct nk_command_buffer *canvas, const struct nk_user_font *font, float x, struct nk_rect area, int style, int glyph, const char *label)
{
	static const char *const keys[] = { "Enter", "Esc", "Tab" };
	float h = font->height * 1.35f, y = area.y + (area.h - h) * 0.5f, w;

	if (glyph == GLYPH_TABS && style != PAD_STYLE_KEYS)
	{
		const char *left = style == PAD_STYLE_XBOX ? "LB" : "L1", *right = style == PAD_STYLE_XBOX ? "RB" : "R1";

		w = nk_ui_cap_glyph(canvas, font, x, y, h, left);
		w += 4.0f + nk_ui_cap_glyph(canvas, font, x + w + 4.0f, y, h, right);
	}
	else if (style == PAD_STYLE_KEYS)
		w = nk_ui_cap_glyph(canvas, font, x, y, h, keys[glyph]);
	else
	{
		nk_ui_face_glyph(canvas, font, nk_rect(x, y, h, h), style, glyph);
		w = h;
	}
	x += w + h * 0.35f;
	nk_draw_text(canvas, nk_rect(x, area.y + (area.h - font->height) * 0.5f, area.w, font->height),
		label, nk_strlen(label), font, nk_rgba(0, 0, 0, 0), nk_ui_shade(150));
	return x + font->width(font->userdata, font->height, label, nk_strlen(label)) + h * 1.2f;
}

// SNG: footer: the real buttons for this pad (or keys), and the scroll hint
static void nk_ui_more_row(struct nk_context *ctx, int more)
{
	const struct nk_user_font *font = ctx->style.font;
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	int style = nk_ui_pad_style();
	struct nk_rect area;
	float x;

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT * 1.4f, 1);
	area = nk_widget_bounds(ctx);
	nk_spacing(ctx, 1);
	nk_stroke_line(canvas, area.x, area.y + 1.0f, area.x + area.w, area.y + 1.0f, 1.0f, nk_ui_shade(30));
	x = area.x + 6.0f;
	x = nk_ui_legend_item(canvas, font, x, area, style, GLYPH_ACCEPT, "Select");
	x = nk_ui_legend_item(canvas, font, x, area, style, GLYPH_BACK, "Back");
	nk_ui_legend_item(canvas, font, x, area, style, GLYPH_TABS, "Switch tab");
	if (more)
		nk_ui_draw_more(ctx, nk_rect(area.x + area.w * 0.6f, area.y, area.w * 0.4f, area.h), 0);
}

static void nk_ui_page_strip(struct nk_context *ctx)
{
	int i;

	for (i = 0; i < s_pages.count; i++)
		if (nk_ui_tab_cell(ctx, s_pages.names[i], i, s_pages.count, i == s_pages.active) && i != s_pages.active)
			s_pages.picked = i;
}

void nk_ui_set_fixed_sections(int fixed)
{
	s_fixed_sections = fixed;
}

// A heading with nothing under it has nothing to collapse.
int nk_ui_is_collapsible_head(const newmenu_item *items, int nitems, int index)
{
	if (s_fixed_sections)
		return 0;
	return nk_ui_is_section_head(&items[index])
		&& index + 1 < nitems && !nk_ui_is_section_head(&items[index + 1]);
}

// Which heading owns this row, counting from 0, or -1 above the first one.
static int nk_ui_section_of(const newmenu_item *items, int nitems, int index)
{
	int section = -1, i;

	for (i = 0; i <= index && i < nitems; i++)
		if (nk_ui_is_section_head(&items[i]))
			section++;
	return section < NK_UI_MAX_SECTIONS ? section : -1;
}

void nk_ui_toggle_section(const newmenu_item *items, int nitems, int index, unsigned int *collapsed)
{
	int section = nk_ui_section_of(items, nitems, index);

	if (section >= 0 && collapsed)
		*collapsed ^= 1u << section;
}

static unsigned int nk_ui_all_sections_collapsed(const newmenu_item *items, int nitems);

#define NK_UI_MIN_TABS	2
#define NK_UI_TABBED_WIDTH_FRAC	0.7f

static int nk_ui_count_tabs(const newmenu_item *items, int nitems)
{
	int i, tabs = 0;

	for (i = 0; i < nitems; i++)
		if (nk_ui_is_collapsible_head(items, nitems, i))
			tabs++;
	return tabs;
}

// SNG: a menu's sections drawn as tabs across the top, one open at a time
int nk_ui_tabs_active(const newmenu_item *items, int nitems)
{
	return GameCfg.UiTabs && nk_ui_count_tabs(items, nitems) >= NK_UI_MIN_TABS;
}

static int nk_ui_open_tab(const newmenu_item *items, int nitems, unsigned int collapsed)
{
	int i;

	for (i = 0; i < nitems; i++)
		if (nk_ui_is_collapsible_head(items, nitems, i) &&
			!((collapsed >> nk_ui_section_of(items, nitems, i)) & 1u))
			return i;
	return -1;
}

static void nk_ui_show_tab(const newmenu_item *items, int nitems, int head, unsigned int *collapsed)
{
	*collapsed = nk_ui_all_sections_collapsed(items, nitems) & ~(1u << nk_ui_section_of(items, nitems, head));
}

static int nk_ui_open_tab_count(const newmenu_item *items, int nitems, unsigned int collapsed)
{
	int i, open = 0;

	for (i = 0; i < nitems; i++)
		if (nk_ui_is_collapsible_head(items, nitems, i) &&
			!((collapsed >> nk_ui_section_of(items, nitems, i)) & 1u))
			open++;
	return open;
}

// exactly one tab open: left alone once it is; else the selected item's, else the first
static void nk_ui_settle_tabs(const newmenu_item *items, int nitems, int citem, unsigned int *collapsed)
{
	int head = -1, i;

	if (nk_ui_open_tab_count(items, nitems, *collapsed) == 1)
		return;

	for (i = citem; i >= 0 && i < nitems; i--)
		if (nk_ui_is_collapsible_head(items, nitems, i))
		{
			head = i;
			break;
		}
	if (head < 0)
		head = nk_ui_open_tab(items, nitems, *collapsed);
	for (i = 0; head < 0 && i < nitems; i++)
		if (nk_ui_is_collapsible_head(items, nitems, i))
			head = i;
	if (head >= 0)
		nk_ui_show_tab(items, nitems, head, collapsed);
}

// Tab / Shift-Tab: the next or previous tab's heading index, opened
int nk_ui_next_tab(const newmenu_item *items, int nitems, unsigned int *collapsed, int direction)
{
	int head = nk_ui_open_tab(items, nitems, *collapsed), i;

	for (i = 0; i < nitems; i++)
	{
		head = (head + direction + nitems) % nitems;
		if (nk_ui_is_collapsible_head(items, nitems, head))
		{
			nk_ui_show_tab(items, nitems, head, collapsed);
			return head;
		}
	}
	return -1;
}

static void nk_ui_tab_list(struct nk_context *ctx, const newmenu_item *items, int nitems)
{
	int i, open = nk_ui_open_tab(items, nitems, nk_ui_collapsed_mask());
	int count = nk_ui_count_tabs(items, nitems), index = 0;

	for (i = 0; i < nitems; i++)
	{
		if (!nk_ui_is_collapsible_head(items, nitems, i))
			continue;
		if (nk_ui_tab_cell(ctx, items[i].text, index++, count, i == open) && s_collapsed)
			nk_ui_show_tab(items, nitems, i, s_collapsed);
	}
}

// Every section folded: what a menu looks like before the player has
// touched it, so it opens as a short list of headings.
static unsigned int nk_ui_all_sections_collapsed(const newmenu_item *items, int nitems)
{
	unsigned int mask = 0;
	int section = 0, i;

	for (i = 0; i < nitems && section < NK_UI_MAX_SECTIONS; i++)
	{
		if (!nk_ui_is_section_head(&items[i]))
			continue;
		if (nk_ui_is_collapsible_head(items, nitems, i))
			mask |= 1u << section;
		section++;
	}
	return mask;
}

// Which sections each menu was left folded in, kept by title for the run of
// the game. The table is small and wraps when full; losing the oldest entry
// only costs one menu its remembered state.
#define NK_UI_SECTION_MEMORY 24
#define NK_UI_SECTION_KEY_LEN 48

static struct
{
	char title[NK_UI_SECTION_KEY_LEN];
	unsigned int mask;
} s_section_memory[NK_UI_SECTION_MEMORY];
static int s_section_memory_used;

int nk_ui_has_sections(const newmenu_item *items, int nitems)
{
	int i;

	for (i = 0; i < nitems; i++)
		if (nk_ui_is_collapsible_head(items, nitems, i))
			return 1;
	return 0;
}

unsigned int nk_ui_recall_sections(const char *title, const newmenu_item *items, int nitems)
{
	int i;

	if (title && title[0])
		for (i = 0; i < s_section_memory_used; i++)
			if (!strcmp(s_section_memory[i].title, title))
				return s_section_memory[i].mask;
	return nk_ui_all_sections_collapsed(items, nitems);
}

void nk_ui_remember_sections(const char *title, unsigned int mask)
{
	int i;

	if (!title || !title[0])
		return;
	for (i = 0; i < s_section_memory_used; i++)
		if (!strcmp(s_section_memory[i].title, title))
		{
			s_section_memory[i].mask = mask;
			return;
		}
	if (s_section_memory_used == NK_UI_SECTION_MEMORY)
		s_section_memory_used = 0;
	snprintf(s_section_memory[s_section_memory_used].title, NK_UI_SECTION_KEY_LEN, "%s", title);
	s_section_memory[s_section_memory_used++].mask = mask;
}

static int nk_ui_section_is_collapsed(const newmenu_item *items, int nitems, int index, unsigned int collapsed)
{
	int section;

	if (nk_ui_is_section_head(&items[index]))
		return 0;	// the heading itself stays put
	section = nk_ui_section_of(items, nitems, index);
	return section >= 0 && (collapsed >> section) & 1u;
}

// A run of radio buttons is one choice, so it is drawn as a single drop-down
// row rather than one row per option: a 50-entry resolution list would
// otherwise bury everything else in the menu.
int nk_ui_radio_run_start(const newmenu_item *items, int index)
{
	while (index > 0 && items[index - 1].type == NM_TYPE_RADIO && items[index - 1].group == items[index].group)
		index--;
	return index;
}

int nk_ui_radio_run_end(const newmenu_item *items, int nitems, int index)
{
	int end = index + 1;

	while (end < nitems && items[end].type == NM_TYPE_RADIO && items[end].group == items[index].group)
		end++;
	return end;
}

// True while a row is not drawn at all: inside a folded section, or one of
// the options a long run hides behind its single summary row.
int nk_ui_item_is_folded(const newmenu_item *items, int nitems, int index, unsigned int collapsed)
{
	int start;

	if (nk_ui_tabs_active(items, nitems) && nk_ui_is_collapsible_head(items, nitems, index))
		return 1;		// it's a tab now
	if (nk_ui_section_is_collapsed(items, nitems, index, collapsed))
		return 1;
	if (items[index].type != NM_TYPE_RADIO)
		return 0;
	start = nk_ui_radio_run_start(items, index);
	if (index == start)
		return 0;
	return nk_ui_radio_run_end(items, nitems, start) - start >= NK_UI_COMBO_MIN_OPTIONS;
}

// The option currently set in a run, or -1 when the choice sits elsewhere in
// the same group (the resolution menu's "use custom values").
int nk_ui_radio_chosen(const newmenu_item *items, int start, int end)
{
	int i;

	for (i = start; i < end; i++)
		if (items[i].value)
			return i;
	return -1;
}

void nk_ui_swap_items(newmenu_item *items, int a, int b)
{
	char *text = items[a].text;
	int value = items[a].value;

	items[a].text = items[b].text;
	items[a].value = items[b].value;
	items[b].text = text;
	items[b].value = value;
}

#define NK_UI_REORDER_BUTTON_ROWS 2

// A priority list (the weapon autoselect menus): each row carries the
// buttons that move it, so the order can be changed with the mouse as well
// as with the arrow keys.
static int nk_ui_reorder_row(struct nk_context *ctx, newmenu_item *items, int nitems, int index)
{
	float button_w = (float)(s_row_h * NK_UI_REORDER_BUTTON_ROWS);
	float label_w = nk_window_get_content_region(ctx).w - button_w * 2 - ctx->style.window.spacing.x * 3;
	int moved = 0;

	nk_layout_row_begin(ctx, NK_STATIC, (float)s_row_h, 3);
	nk_layout_row_push(ctx, button_w);
	if (nk_button_label(ctx, "UP") && index > 0)
	{
		nk_ui_swap_items(items, index, index - 1);
		moved = 1;
	}
	nk_layout_row_push(ctx, button_w);
	if (nk_button_label(ctx, "DOWN") && index + 1 < nitems)
	{
		nk_ui_swap_items(items, index, index + 1);
		moved = 1;
	}
	nk_layout_row_push(ctx, label_w > 0.0f ? label_w : button_w);
	nk_label(ctx, items[index].text, NK_TEXT_LEFT);
	nk_layout_row_end(ctx);
	nk_layout_row_dynamic(ctx, (float)s_row_h, 1);
	return moved;
}

#define NK_UI_INLINE_LABEL_FRAC	0.42f
#define NK_UI_INLINE_LABEL_MAX_FRAC	0.7f

// Settings menus draw their links as slim rows, not full-width buttons.
static int s_link_rows;

// SNG: a row that opens something: label left, value and ">" right
static int nk_ui_link_row(struct nk_context *ctx, const char *label, const char *value)
{
	struct nk_rect row;
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	const struct nk_user_font *font = ctx->style.font;
	struct nk_input *in = &ctx->input;
	char right[NM_MAX_TEXT_LEN + 4];
	float right_w, text_y;
	int hovered;

	nk_ui_note(label, NK_UI_TOGGLE_EXTRA_ROWS);
	if (!nk_widget(&row, ctx))
		return 0;
	hovered = nk_input_is_mouse_hovering_rect(in, row);
	nk_fill_rect(canvas, row, NK_UI_ROUNDING, hovered ? nk_ui_shade(20) : nk_ui_shade(12));
	snprintf(right, sizeof(right), "%s%s>", value ? value : "", value ? "   " : "");
	right_w = font->width(font->userdata, font->height, right, nk_strlen(right));
	text_y = row.y + (row.h - font->height) * 0.5f;
	nk_draw_text(canvas, nk_rect(row.x + 6.0f, text_y, row.w - right_w - 18.0f, font->height),
		label, nk_strlen(label), font, nk_rgba(0, 0, 0, 0), hovered ? NK_UI_ACCENT_BRIGHT : ctx->style.text.color);
	nk_draw_text(canvas, nk_rect(row.x + row.w - right_w - 6.0f, text_y, right_w, font->height),
		right, nk_strlen(right), font, nk_rgba(0, 0, 0, 0), NK_UI_ACCENT);
	return nk_input_is_mouse_click_in_rect(in, NK_BUTTON_LEFT, row);
}

// Set by the drop-down to the option it picked, so the menu reports the
// option's own index to its handler rather than the row's.
static int s_radio_pick = -1;

// The one row a long option run gets: it shows what is set and opens a list
// of its own to change it, so the menu around it never grows.
static int nk_ui_option_run_row(struct nk_context *ctx, const newmenu_item *items, int start, int end)
{
	int chosen = nk_ui_radio_chosen(items, start, end);
	const char *label = start > 0 && items[start - 1].type == NM_TYPE_TEXT && !nk_ui_is_section_head(&items[start - 1]) ? NULL : "Mode";

	return nk_ui_link_row(ctx, label ? label : "", chosen < 0 ? "---" : items[chosen].text);
}

// A text row in capitals is a section heading; the accent colour makes the
// groups easy to pick apart. A digit rules one out: a value readout like
// "(200 FPS)" is all caps too, and folding the rows under it hid them.
static int nk_ui_is_heading(const char *text)
{
	int capitals = 0;
	const char *c;

	for (c = text; *c; c++)
	{
		if (*c >= 'a' && *c <= 'z')
			return 0;
		if (*c >= '0' && *c <= '9')
			return 0;
		if (*c >= 'A' && *c <= 'Z')
			capitals++;
	}
	return capitals > 0;
}

// A heading that owns rows is a flat accent-coloured button: clicking it
// folds its section away, so a long menu can be cut down to the part in hand.
static int nk_ui_section_head_row(struct nk_context *ctx, const char *text, int collapsed)
{
	struct nk_style_button saved = ctx->style.button;
	char label[NM_MAX_TEXT_LEN + 8];
	int clicked;

	snprintf(label, sizeof(label), "%s  %s", collapsed ? "+" : "-", text);
	if (s_head_font.ready)
		nk_style_push_font(ctx, &s_head_font.handle);
	ctx->style.button.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
	ctx->style.button.hover = nk_style_item_color(nk_ui_shade(24));
	ctx->style.button.active = nk_style_item_color(nk_ui_shade(36));
	ctx->style.button.border = 0.0f;
	ctx->style.button.text_normal = NK_UI_ACCENT_BRIGHT;
	ctx->style.button.text_hover = NK_UI_ACCENT_BRIGHT;
	ctx->style.button.text_active = NK_UI_ACCENT_BRIGHT;
	ctx->style.button.text_alignment = NK_TEXT_LEFT;
	clicked = nk_button_label(ctx, label);
	ctx->style.button = saved;
	if (s_head_font.ready)
		nk_style_pop_font(ctx);
	return clicked;
}

// Returns 1 if the player changed this item's value this frame.
static int nk_ui_menu_item_widget(struct nk_context *ctx, newmenu_item *items, int nitems, int index, int *selected, int focus_input);

#define NK_UI_CURRENT_ITEM_THICKNESS 2.0f

// SNG: section heading: small accent caps over a hairline rule
static void nk_ui_section_label(struct nk_context *ctx, const char *text)
{
	struct nk_rect row;
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	const struct nk_user_font *font = ctx->style.font;
	float base;

	if (!nk_widget(&row, ctx))
		return;
	base = row.y + row.h - 2.0f;
	nk_draw_text(canvas, nk_rect(row.x, base - font->height - 2.0f, row.w, font->height),
		text, nk_strlen(text), font, nk_rgba(0, 0, 0, 0), NK_UI_ACCENT);
	nk_stroke_line(canvas, row.x, base, row.x + row.w, base, 1.0f, NK_UI_ACCENT_DIM);
}

// the keyboard's row: a soft tint
static void nk_ui_mark_current(struct nk_context *ctx, struct nk_rect r)
{
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_color tint = NK_UI_ACCENT;

	tint.a = 40;
	nk_fill_rect(canvas, r, NK_UI_ROUNDING, tint);
}

// Wraps the widget so the keyboard-selected item gets an outline.
// Extra space to pull into view above a row: the heading that labels it is
// a row of its own, and stopping at the row itself leaves it clipped.
static float nk_ui_reveal_lead(const newmenu_item *items, int nitems, int index)
{
	unsigned int collapsed = nk_ui_collapsed_mask();
	int i;

	for (i = index - 1; i >= 0; i--)
	{
		if (nk_ui_item_is_folded(items, nitems, i, collapsed))
			continue;
		if (!nk_ui_is_section_head(&items[i]))
			return 0.0f;
		return s_row_h + s_ctx->style.window.spacing.y + (float)(s_row_h / NK_UI_HEAD_LEAD_DIVISOR);
	}
	return 0.0f;
}

// scrolls the pane the item sits in -- a group inside a tabbed panel, so the
// tabs above it stay put -- not the whole window
static void nk_ui_reveal_rect(struct nk_context *ctx, struct nk_rect item, float lead)
{
	struct nk_panel *layout = ctx->current->layout;
	struct nk_rect view;
	float shift = 0.0f;

	while (layout->parent && (layout->flags & NK_WINDOW_NO_SCROLLBAR))
		layout = layout->parent;	// a column inside a scrolling page
	view = layout->clip;
	if (!layout->offset_y)
		return;
	if (item.y - lead < view.y)
		shift = item.y - lead - view.y;
	else if (item.y + item.h > view.y + view.h)
		shift = (item.y + item.h) - (view.y + view.h);
	if (shift == 0.0f)
		return;
	shift += (float)*layout->offset_y;
	*layout->offset_y = (nk_uint)(shift < 0.0f ? 0.0f : shift);
}

static int nk_ui_menu_item(struct nk_context *ctx, newmenu_item *items, int nitems, int index, int *selected, int focus_input, int is_current, int reveal)
{
	struct nk_rect bounds = nk_widget_bounds(ctx);
	int changed = nk_ui_menu_item_widget(ctx, items, nitems, index, selected, focus_input);

	if (is_current && reveal)
		nk_ui_reveal_rect(ctx, bounds, nk_ui_reveal_lead(items, nitems, index));

	if (is_current && (items[index].type != NM_TYPE_TEXT || nk_ui_is_collapsible_head(items, nitems, index)))
		nk_ui_mark_current(ctx, bounds);
	return changed;
}

static int nk_ui_menu_item_widget(struct nk_context *ctx, newmenu_item *items, int nitems, int index, int *selected, int focus_input)
{
	newmenu_item *item = &items[index];
	int value = item->value;
	nk_bool checked;

	switch (item->type)
	{
		case NM_TYPE_TEXT:
			if (!item->text[0])
				nk_spacing(ctx, 1);
			else if (strchr(item->text, '\n'))
				nk_ui_message_lines(ctx, item->text);
			else if (nk_ui_is_collapsible_head(items, nitems, index))
			{
				if (nk_ui_section_head_row(ctx, item->text, nk_ui_section_is_collapsed(items, nitems, index + 1, nk_ui_collapsed_mask())))
					nk_ui_toggle_section(items, nitems, index, s_collapsed);
			}
			else if (s_col_count)
				nk_ui_table_row(ctx, item->text, 0);
			else if (nk_ui_is_heading(item->text))
				nk_ui_section_label(ctx, item->text);
			else
				nk_label(ctx, item->text, NK_TEXT_LEFT);
			return 0;

		case NM_TYPE_MENU:
			// Every row of a table screen goes through the column layout,
			// tabs or not: a row that is only its number (an empty netgame
			// slot) would otherwise centre that number as a button label.
			if (s_col_count)
			{
				if (nk_ui_table_row(ctx, item->text, 1))
					*selected = index;
			}
			else if (s_link_rows ? nk_ui_link_row(ctx, item->text, NULL) : nk_button_label(ctx, item->text))
				*selected = index;
			return 0;

		case NM_TYPE_CHECK:
			checked = value ? nk_true : nk_false;
			nk_checkbox_label(ctx, item->text, &checked);
			item->value = checked ? 1 : 0;
			return item->value != value;

		case NM_TYPE_RADIO:
		{
			int start = nk_ui_radio_run_start(items, index);
			int end = nk_ui_radio_run_end(items, nitems, start);

			if (end - start >= NK_UI_COMBO_MIN_OPTIONS)
			{
				if (nk_ui_option_run_row(ctx, items, start, end))
					*selected = index;
				return 0;
			}
			if (nk_option_label(ctx, item->text, value == 1) && value != 1)
			{
				nk_ui_select_radio(items, nitems, index);
				return 1;
			}
			return 0;
		}

		case NM_TYPE_SLIDER:
		{
			const struct nk_user_font *font = ctx->style.font;
			float row_w = NK_MAX(nk_window_get_content_region(ctx).w, 1.0f);
			float label_w = font->width(font->userdata, font->height, item->text, nk_strlen(item->text))
				+ ctx->style.text.padding.x * 2 + ctx->style.window.spacing.x;
			float frac = NK_CLAMP(NK_UI_INLINE_LABEL_FRAC, label_w / row_w, NK_UI_INLINE_LABEL_MAX_FRAC);
			float split[2];

			split[0] = frac;	// a long label pushes the bar over rather than being cut
			split[1] = 1.0f - frac;
			nk_ui_drop_empty_row(ctx);
			nk_layout_row(ctx, NK_DYNAMIC, (float)s_row_h, 2, split);
			nk_label(ctx, item->text, NK_TEXT_LEFT);
			nk_ui_slider_int(ctx, item->min_value, &item->value, item->max_value, 1);
			nk_layout_row_dynamic(ctx, (float)s_row_h, 1);
			return item->value != value;
		}

		case NM_TYPE_NUMBER:
			nk_property_int(ctx, item->text, item->min_value, &item->value, item->max_value, 1, 1);
			return item->value != value;

		case NM_TYPE_INPUT:
		case NM_TYPE_INPUT_MENU:
		{
			char before[NM_MAX_TEXT_LEN + 1];

			snprintf(before, sizeof(before), "%s", item->text);
			if (focus_input)
				nk_edit_focus(ctx, NK_EDIT_FIELD);
			nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, item->text, item->text_len + 1, nk_filter_default);
			return strcmp(before, item->text) != 0;
		}
	}
	return 0;
}

// a menu that sets things, rather than one that only leads elsewhere
static int nk_ui_is_settings_menu(const newmenu_item *items, int nitems)
{
	int i;

	for (i = 0; i < nitems; i++)
		if (items[i].type == NM_TYPE_CHECK || items[i].type == NM_TYPE_SLIDER || items[i].type == NM_TYPE_RADIO ||
			items[i].type == NM_TYPE_NUMBER || items[i].type == NM_TYPE_INPUT)
			return 1;
	return 0;
}

static float nk_ui_menu_width(int screen_width, int is_table)
{
	float wanted = screen_width * (is_table ? NK_UI_TABLE_WIDTH_FRAC : NK_UI_MENU_WIDTH_FRAC) * nk_ui_width_factor();
	float least = (float)(NK_UI_ROW_HEIGHT * NK_UI_MENU_MIN_WIDTH_ROWS);
	float limit = screen_width * NK_UI_MENU_MAX_HEIGHT_FRAC;

	if (wanted < least)
		wanted = least;
	return wanted < limit ? wanted : limit;
}

// Grows `base` until the heading, message body and every item fit inside the
// window padding and scroll bar, up to most of the screen.
static float nk_ui_fit_width(float base, int screen_width, const char *heading, const char *body, const newmenu_item *items, int nitems)
{
	float chrome = s_ctx->style.window.padding.x * 2 + s_ctx->style.window.border * 2 + s_row_h * NK_UI_SCROLLBAR_ROWS;
	float need = 0.0f, item_need;
	int i;

	if (heading && s_title_font.ready)
		need = nk_ui_text_width(&s_title_font, heading) / s_title_font.scale + s_ctx->style.window.padding.x * 4;
	if (body)
		need = max(need, nk_ui_text_width(&s_body_font, body) + chrome);
	for (i = 0; i < nitems; i++)
	{
		item_need = nk_ui_item_width(&items[i]) + chrome;
		need = max(need, item_need);
	}
	return min(max(base, need), screen_width * NK_UI_MAX_SCREEN_FRAC);
}

static float nk_ui_menu_height_px(int nrows, float extra_px, int screen_height)
{
	float row_stride = NK_UI_ROW_HEIGHT + s_ctx->style.window.spacing.y;
	float wanted = nrows * row_stride + extra_px + NK_UI_MENU_CHROME_HEIGHT;
	float limit = screen_height * NK_UI_MENU_MAX_HEIGHT_FRAC;

	return wanted < limit ? wanted : limit;
}

static int muted_menu(int has_focus)
{
	return !has_focus || s_drawing_underneath;
}

// Takes effect next frame, when the fonts are re-baked at the new size.
static void nk_ui_fit_to_screen(float wanted, int screen_height)
{
	float limit = screen_height * NK_UI_MENU_MAX_HEIGHT_FRAC;
	float fit = s_fit_scale;

	if (wanted > limit)
		fit = s_fit_scale * limit / wanted;
	else if (s_fit_scale < 1.0f && wanted * NK_UI_FIT_SLACK < limit)
		fit = min(1.0f, s_fit_scale * limit / (wanted * NK_UI_FIT_SLACK));
	s_fit_scale = max(NK_UI_FIT_MIN, fit);
}

static float nk_ui_menu_height(int nrows, int screen_height)
{
	return nk_ui_menu_height_px(nrows, 0.0f, screen_height);
}

#define NK_UI_MAX_PANEL_COLUMNS 1
// Below this a column is too stubby to be worth splitting into.
#define NK_UI_MIN_COLUMN_ROWS 8

// Rows one item draws into. A slider is a label row plus a bar row, and a
// text row wraps; getting this wrong clips the bottom of a column.
// `content_w` of 0 measures without wrapping, for callers sizing the panel.
static int nk_ui_item_rows(const newmenu_item *item, float content_w)
{
	if (nk_ui_is_section_head(item))
		return NK_UI_HEAD_ROW_ROWS;
	// A tabbed row is drawn as one table row, never wrapped.
	if (item->type == NM_TYPE_TEXT && item->text[0] && content_w > 0.0f
		&& !strchr(item->text, '\t'))
		return nk_ui_count_wrapped(&s_body_font, item->text, content_w);
	return 1;
}

// A short gap under a heading whose section is open, sized in pixels so it
// stays a fraction of a row rather than a whole one.
#define NK_UI_HEAD_GAP_DIVISOR 16

static int nk_ui_head_has_gap(const newmenu_item *items, int nitems, int index)
{
	if (!nk_ui_is_section_head(&items[index]) || index + 1 >= nitems)
		return 0;
	return !nk_ui_item_is_folded(items, nitems, index + 1, nk_ui_collapsed_mask());
}

// A menu taller than the screen is laid out side by side instead of made to
// scroll: wide beats tall. Breaks fall on section headings so a group never
// straddles two columns. Fills col_start[0..ncols] with item indices.
static int nk_ui_plan_columns(const newmenu_item *items, int nitems, int rows_per_col, int *col_start)
{
	unsigned int collapsed = nk_ui_collapsed_mask();
		int nrows = 0, ncols, target, used = 0, col = 1, i;

	for (i = 0; i < nitems; i++)
		if (!nk_ui_item_is_folded(items, nitems, i, collapsed))
			nrows += nk_ui_item_rows(&items[i], 0.0f);

	col_start[0] = 0;
	col_start[1] = nitems;
	if (rows_per_col < NK_UI_MIN_COLUMN_ROWS || nrows <= rows_per_col)
		return 1;

	ncols = (nrows + rows_per_col - 1) / rows_per_col;
	if (ncols > NK_UI_MAX_PANEL_COLUMNS)
		ncols = NK_UI_MAX_PANEL_COLUMNS;
	// A split panel has no scrollbar, so only split when every row still
	// fits; otherwise stay one column and let it scroll.
	if (nrows > ncols * rows_per_col)
		return 1;
	target = (nrows + ncols - 1) / ncols;

	for (i = 0; i < nitems && col < ncols; i++)
	{
		if (nk_ui_item_is_folded(items, nitems, i, collapsed))
			continue;
		if (used && (nk_ui_is_section_head(&items[i]) ? used >= target : used >= rows_per_col))
		{
			col_start[col++] = i;
			used = 0;
		}
		used += nk_ui_item_rows(&items[i], 0.0f);
	}
	while (col <= ncols)
		col_start[col++] = nitems;
	return ncols;
}

// Rows a column spends on `items[first..last)`.
static int nk_ui_column_rows(const newmenu_item *items, int nitems, int first, int last, float content_w)
{
	unsigned int collapsed = nk_ui_collapsed_mask();
		int rows = 0, i;

	for (i = first; i < last; i++)
		if (!nk_ui_item_is_folded(items, nitems, i, collapsed))
			rows += nk_ui_item_rows(&items[i], content_w);
	return rows;
}

// Pixels a column spends on the gaps under its open headings.
static float nk_ui_column_gap_px(const newmenu_item *items, int nitems, int first, int last)
{
	unsigned int collapsed = nk_ui_collapsed_mask();
	float spacing = s_ctx->style.window.spacing.y;
	float lead = s_row_h / NK_UI_HEAD_LEAD_DIVISOR + spacing;
	float trail = s_row_h / NK_UI_HEAD_GAP_DIVISOR + spacing;
	float total = 0.0f;
	int i;

	for (i = first; i < last; i++)
	{
		if (nk_ui_item_is_folded(items, nitems, i, collapsed) || !nk_ui_is_section_head(&items[i]))
			continue;
		if (i > first)
			total += lead;
		if (nk_ui_head_has_gap(items, nitems, i))
			total += trail;
	}
	return total;
}

struct nk_ui_menu_draw
{
	int reveal;	// scroll the view to the current item this frame
	newmenu_item *items;
	int nitems, citem, refocus, reorder, muted, focus_first_input, first_input;
	int *changed, *selected;
};

// A blank row of `height` pixels; Nuklear resumes at the normal row height.
// A row declared but never filled still takes its height when the next one
// is declared; forget it instead, so a re-layout adds no blank line.
static void nk_ui_drop_empty_row(struct nk_context *ctx)
{
	struct nk_panel *layout = ctx->current->layout;

	if (layout->row.index == 0)
		layout->row.height = 0.0f;
}

static void nk_ui_gap_row(struct nk_context *ctx, int height)
{
	nk_layout_row_dynamic(ctx, (float)height, 1);
	nk_spacing(ctx, 1);
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
}

// Draws items[first..last) as ordinary rows; stops early once one is chosen.
static void nk_ui_draw_items(struct nk_context *ctx, struct nk_ui_menu_draw *d, int first, int last)
{
	int i;

	for (i = first; i < last; i++)
	{
		if (d->reorder)
		{
			struct nk_rect row = nk_widget_bounds(ctx);

			if (nk_ui_reorder_row(ctx, d->items, d->nitems, i) && *d->changed < 0)
				*d->changed = i;
			if (i == d->citem && !d->muted)
				nk_stroke_rect(nk_window_get_canvas(ctx), row, 0, NK_UI_CURRENT_ITEM_THICKNESS, NK_UI_ACCENT_BRIGHT);
			continue;
		}
		if (nk_ui_item_is_folded(d->items, d->nitems, i, nk_ui_collapsed_mask()))
			continue;
		// Not on the first row: the layout call would skip a whole unused row.
		if (i > first && nk_ui_is_section_head(&d->items[i]))
			nk_ui_gap_row(ctx, s_row_h / NK_UI_HEAD_LEAD_DIVISOR);
		s_radio_pick = -1;
		// Focus is claimed only on the frame the keyboard lands on a field.
		// Claiming it every frame stole every keystroke for the first one.
		if (nk_ui_menu_item(ctx, d->items, d->nitems, i, d->selected,
				d->refocus == NK_UI_REFOCUS_CLAIM && (i == d->citem || (d->focus_first_input && i == d->first_input)),
				i == d->citem && !d->muted, d->reveal) && *d->changed < 0)
			*d->changed = s_radio_pick >= 0 ? s_radio_pick : i;
		if (*d->selected >= 0 && *d->selected == i)
			return;
		// A heading with its section open gets air under it; a folded one
		// would only stack its gap onto the next heading's leading blank.
		if (nk_ui_head_has_gap(d->items, d->nitems, i))
			nk_ui_gap_row(ctx, s_row_h / NK_UI_HEAD_GAP_DIVISOR);
	}
}

#define NK_UI_TWO_COL_MIN_ROWS	28	// pane width, in row heights, worth splitting
#define NK_UI_COL_SLACK_ROWS	1

static float nk_ui_items_height(const newmenu_item *items, int nitems, int first, int last, float content_w)
{
	unsigned int collapsed = nk_ui_collapsed_mask();
	float stride = NK_UI_ROW_HEIGHT + s_ctx->style.window.spacing.y;
	float total = nk_ui_column_gap_px(items, nitems, first, last);
	int i;

	for (i = first; i < last; i++)
		if (!nk_ui_item_is_folded(items, nitems, i, collapsed))
			total += nk_ui_item_rows(&items[i], content_w) * stride;
	return total;
}

// the section heading that best halves the rows, or -1 with too few sections
static int nk_ui_column_split(const newmenu_item *items, int nitems, float content_w)
{
	float whole = nk_ui_items_height(items, nitems, 0, nitems, content_w), best = whole;
	int i, split = -1;

	for (i = 1; i < nitems; i++)
	{
		float diff;

		if (!nk_ui_is_section_head(&items[i]))
			continue;
		diff = NK_ABS(whole - 2.0f * nk_ui_items_height(items, nitems, 0, i, content_w));
		if (diff < best)
			best = diff, split = i;
	}
	return split;
}

static const newmenu_item *s_pane_items;
static int s_pane_split = -1;

// where the open pane's right column starts, -1 for one column
int nk_ui_pane_split(const void *items)
{
	return items == (const void *)s_pane_items ? s_pane_split : -1;
}

#define NK_UI_CARD_SHADE		10
#define NK_UI_CARD_BORDER_SHADE		30
#define NK_UI_MAX_CARDS			32

// one card per section: the rows from a heading up to the next
static int nk_ui_section_shown(const newmenu_item *items, int nitems, int first, int last)
{
	unsigned int collapsed = nk_ui_collapsed_mask();
	int i;

	for (i = first; i < last; i++)
		if (!nk_ui_item_is_folded(items, nitems, i, collapsed))
			return 1;
	return 0;
}

// sections folded away (the closed tabs) get no card
static int nk_ui_section_starts(const newmenu_item *items, int nitems, int *starts, int most)
{
	int i, next, count = 0;

	for (i = 0; i < nitems && count < most; i = next)
	{
		for (next = i + 1; next < nitems && !nk_ui_is_section_head(&items[next]); next++)
			;
		if (nk_ui_section_shown(items, nitems, i, next))
			starts[count++] = i;
	}
	return count;
}

#define NK_UI_CARD_PAD_FRAC	0.55f	// inner padding, in rows
#define NK_UI_CARD_GAP_FRAC	0.5f	// air between cards, in rows

static struct nk_vec2 nk_ui_card_padding(void)
{
	float pad = s_row_h * NK_UI_CARD_PAD_FRAC;

	return nk_vec2(pad, pad);
}

static float nk_ui_card_gap(void)
{
	return s_row_h * NK_UI_CARD_GAP_FRAC;
}

static float nk_ui_card_height(struct nk_context *ctx, const newmenu_item *items, int nitems, int first, int last, float w)
{
	return nk_ui_items_height(items, nitems, first, last, w - nk_ui_card_padding().x * 2) + nk_ui_card_padding().y * 2
		+ ctx->style.window.spacing.y * 2 + 4.0f;
}

// SNG: a section in a softly bordered box of its own
static void nk_ui_draw_card(struct nk_context *ctx, struct nk_ui_menu_draw *d, int first, int last, float h, int index, int first_in_column)
{
	char name[16];

	snprintf(name, sizeof(name), "card%d", index);
	if (!first_in_column)
		nk_ui_gap_row(ctx, (int)nk_ui_card_gap());
	nk_ui_drop_empty_row(ctx);
	nk_layout_row_dynamic(ctx, h, 1);
	nk_style_push_style_item(ctx, &ctx->style.window.fixed_background, nk_style_item_color(nk_ui_shade(NK_UI_CARD_SHADE)));
	nk_style_push_color(ctx, &ctx->style.window.group_border_color, nk_ui_shade(NK_UI_CARD_BORDER_SHADE));
	nk_style_push_vec2(ctx, &ctx->style.window.group_padding, nk_ui_card_padding());
	if (nk_group_begin(ctx, name, NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR))
	{
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
		nk_ui_draw_items(ctx, d, first, last);
		nk_group_end(ctx);
	}
	nk_style_pop_vec2(ctx);
	nk_style_pop_color(ctx);
	nk_style_pop_style_item(ctx);
}

// cards [from, to) stacked down one column
static void nk_ui_draw_card_column(struct nk_context *ctx, struct nk_ui_menu_draw *d, const int *starts, int count, int from, int to, float w)
{
	int c, end;

	for (c = from; c < to; c++)
	{
		end = c + 1 < count ? starts[c + 1] : d->nitems;
		nk_ui_draw_card(ctx, d, starts[c], end, nk_ui_card_height(ctx, d->items, d->nitems, starts[c], end, w), c, c == from);
	}
}

static float nk_ui_card_column_height(struct nk_context *ctx, const newmenu_item *items, int nitems, const int *starts, int count, int from, int to, float w)
{
	float total = 0.0f;
	int c;

	for (c = from; c < to; c++)
		total += nk_ui_card_height(ctx, items, nitems, starts[c], c + 1 < count ? starts[c + 1] : nitems, w)
			+ ctx->style.window.spacing.y + (c > from ? nk_ui_card_gap() + ctx->style.window.spacing.y : 0.0f);
	return total;
}

// SNG: a settings pane as cards, whole sections only, in two columns that
// scroll together when the pane is wide enough
static void nk_ui_draw_pane(struct nk_context *ctx, struct nk_ui_menu_draw *d)
{
	float pane_w = nk_window_get_content_region(ctx).w;
	float col_w = pane_w * 0.5f - ctx->style.window.spacing.x;
	int starts[NK_UI_MAX_CARDS];
	int count = nk_ui_section_starts(d->items, d->nitems, starts, NK_UI_MAX_CARDS);
	int split = pane_w >= NK_UI_TWO_COL_MIN_ROWS * s_row_h ? nk_ui_column_split(d->items, d->nitems, col_w) : -1;
	int split_card = count, c;
	float h;

	s_pane_items = d->items;
	s_pane_split = split;
	if (count < 2)
	{
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
		nk_ui_draw_items(ctx, d, 0, d->nitems);
		return;
	}
	if (split < 0)
	{
		nk_ui_draw_card_column(ctx, d, starts, count, 0, count, pane_w);
		return;
	}
	col_w -= nk_ui_card_gap();
	for (c = 0; c < count; c++)
		if (starts[c] == split)
			split_card = c;
	h = max(nk_ui_card_column_height(ctx, d->items, d->nitems, starts, count, 0, split_card, col_w),
		nk_ui_card_column_height(ctx, d->items, d->nitems, starts, count, split_card, count, col_w))
		+ ctx->style.window.group_padding.y * 2;
	nk_layout_row_dynamic(ctx, h, 2);
	nk_style_push_vec2(ctx, &ctx->style.window.group_padding, nk_vec2(nk_ui_card_gap() * 0.5f, 0.0f));
	if (nk_group_begin(ctx, "left", NK_WINDOW_NO_SCROLLBAR))
	{
		nk_ui_draw_card_column(ctx, d, starts, count, 0, split_card, col_w);
		nk_group_end(ctx);
	}
	if (nk_group_begin(ctx, "right", NK_WINDOW_NO_SCROLLBAR))
	{
		nk_ui_draw_card_column(ctx, d, starts, count, split_card, count, col_w);
		nk_group_end(ctx);
	}
	nk_style_pop_vec2(ctx);
}

// One frame of a newmenu panel, drawn over whatever the game already drew.
// Reports at most one interaction per frame through *changed / *selected
// (item index, or -1); the caller turns those into EVENT_NEWMENU_* events.
// Only the front window takes input, so a panel stacked under another one
// can't be clicked through. `id` keeps each menu's Nuklear window distinct.
void nk_ui_newmenu_frame(const void *id, const char *title, const char *subtitle, newmenu_item *items, int nitems, int citem, int refocus, int reorder, unsigned int *collapsed, int has_focus, int *changed, int *selected)
{
	int width = grd_curscreen->sc_w, height = grd_curscreen->sc_h;
	int layout_w = nk_ui_layout_width(grd_curscreen->sc_w, grd_curscreen->sc_h);
	int heading_is_subtitle = nk_ui_subtitle_is_heading(title, subtitle);
	const char *body = heading_is_subtitle ? NULL : subtitle;
	const char *heading = s_pages.count && s_pages.title ? s_pages.title : (title ? title : (heading_is_subtitle ? subtitle : NULL));
	float row_stride;
	int head_rows = 0, tall_rows, rows_per_col;
	float tall_gap_px;
	int heading_wraps = 0;
	float content_w, table_w, header_w;
	float panel_w, panel_h, column_h;
	int col_start[NK_UI_MAX_PANEL_COLUMNS + 1];
	int ncols = 1;
	int has_table = 0, table_picks = 0, wide_table = 0;
	nk_flags flags = NK_WINDOW_BORDER;
	char name[24];
	struct nk_input saved_input;
	int swallowed = 0;
	struct nk_ui_menu_draw draw;
	int muted;
	int i, c;

	*changed = -1;
	*selected = -1;
	s_collapsed = collapsed;
	if (collapsed && nk_ui_tabs_active(items, nitems))
		nk_ui_settle_tabs(items, nitems, citem, collapsed);
	nk_ui_init_once();
	nk_ui_sync_fonts();
	nk_ui_claim_panel(id);

	draw.items = items;
	draw.nitems = nitems;
	draw.citem = citem;
	draw.refocus = refocus;
	draw.reorder = reorder;
	draw.changed = changed;
	draw.selected = selected;
	draw.first_input = -1;
	draw.reveal = 0;
	draw.focus_first_input = has_focus && !s_drawing_underneath;

	for (i = 0; i < nitems; i++)
	{
		if (items[i].text && strchr(items[i].text, '\t'))
		{
			has_table = 1;
			if (items[i].type != NM_TYPE_TEXT)
				table_picks = 1;
		}
		if (items[i].type == NM_TYPE_MENU)
			draw.focus_first_input = 0;
		else if (items[i].type == NM_TYPE_INPUT && draw.first_input < 0)
			draw.first_input = i;
	}

	row_stride = NK_UI_ROW_HEIGHT + s_ctx->style.window.spacing.y;
	s_item_font = &s_body_font;
	table_w = nk_ui_measure_table(items, nitems);
	panel_w = nk_ui_menu_width(layout_w, has_table);
	panel_w = nk_ui_fit_width(panel_w, layout_w, heading, subtitle, items, nitems);
	if (table_w > 0.0f)
		panel_w = min(max(panel_w, table_w + s_ctx->style.window.padding.x * 2 + s_row_h * NK_UI_SCROLLBAR_ROWS), layout_w * NK_UI_MAX_SCREEN_FRAC);
	header_w = panel_w - s_ctx->style.window.padding.x * 2 - s_row_h * NK_UI_SCROLLBAR_ROWS;

	// A heading too long for the title bar even in the small font becomes
	// wrapped rows inside the panel instead of running off its edge.
	heading_wraps = heading && heading[0]
		&& nk_ui_text_width(s_head_font.ready ? &s_head_font : &s_body_font, heading) > header_w;
	if (heading_wraps)
		head_rows += nk_ui_count_wrapped(s_head_font.ready ? &s_head_font : &s_body_font, heading, header_w);
	if (body)
		head_rows += nk_ui_count_wrapped(&s_body_font, body, header_w);

	rows_per_col = (int)((height * NK_UI_MENU_MAX_HEIGHT_FRAC - NK_UI_MENU_CHROME_HEIGHT) / row_stride) - head_rows;
	// A reference table (the key lists) reads fine side by side. A table you
	// pick rows out of -- the mission browser, the netgame list -- must stay
	// one column: splitting it squeezes the cells until they clip.
	if (has_table && (table_picks
			|| table_w * 2.0f + s_ctx->style.window.padding.x * 3 > layout_w * NK_UI_MAX_SCREEN_FRAC))
		wide_table = 1;
	if (!reorder && !wide_table)
		ncols = nk_ui_plan_columns(items, nitems, rows_per_col, col_start);
	else
	{
		col_start[0] = 0;
		col_start[1] = nitems;
	}
	if (ncols > 1)
		panel_w = min(panel_w * ncols, layout_w * NK_UI_MAX_SCREEN_FRAC);
	content_w = panel_w - s_ctx->style.window.padding.x * 2 - s_row_h * NK_UI_SCROLLBAR_ROWS;
	if (ncols > 1)
		content_w = (content_w - s_ctx->style.window.spacing.x * (ncols - 1)) / ncols;
	nk_ui_fit_table(content_w);

	tall_rows = 0;
	tall_gap_px = 0.0f;
	for (c = 0; c < ncols; c++)
	{
		int rows = nk_ui_column_rows(items, nitems, col_start[c], col_start[c + 1], content_w);

		if (rows > tall_rows)
		{
			tall_rows = rows;
			tall_gap_px = nk_ui_column_gap_px(items, nitems, col_start[c], col_start[c + 1]);
		}
	}
	if (!muted_menu(has_focus) && (has_table || !GameCfg.UiFitMenus || nk_ui_tabs_active(items, nitems) || s_pages.count))
		s_fit_scale = 1.0f;		// lists scroll at the player's own size
	else if (!muted_menu(has_focus))
		nk_ui_fit_to_screen((head_rows + tall_rows) * row_stride + tall_gap_px + NK_UI_MENU_CHROME_HEIGHT, height);
	// Every panel is as tall as what it holds, capped at most of the screen.
	panel_h = nk_ui_menu_height_px(head_rows + tall_rows, tall_gap_px, height);
	if (nk_ui_tabs_active(items, nitems) || s_pages.count)
	{
		// tabbed menus hold one size, whichever tab is open: room to spare
		panel_h = height * NK_UI_MENU_MAX_HEIGHT_FRAC;
		panel_w = max(panel_w, min(layout_w * NK_UI_TABBED_WIDTH_FRAC * nk_ui_width_factor(),
			layout_w * NK_UI_MAX_SCREEN_FRAC));
	}
	column_h = panel_h - NK_UI_MENU_CHROME_HEIGHT - head_rows * row_stride;
	if (column_h < row_stride)
		column_h = row_stride;

	if (heading && heading[0] && !heading_wraps)
		flags |= NK_WINDOW_TITLE;
	if (!has_focus || s_drawing_underneath)
		flags |= NK_WINDOW_NO_INPUT;
	if (ncols > 1 || s_pages.count || nk_ui_tabs_active(items, nitems))
		flags |= NK_WINDOW_NO_SCROLLBAR;	// the inner pane scrolls, not the panel
	snprintf(name, sizeof(name), "nm%p", id);
	muted = !has_focus || s_drawing_underneath;
	draw.muted = muted;
	// Follow the selection only when it actually moves, so the wheel stays
	// free to scroll away from it.
	if (!muted)
	{
		draw.reveal = refocus || id != s_reveal_id || citem != s_reveal_citem;
		s_reveal_id = id;
		s_reveal_citem = citem;
	}
	if (muted)
		saved_input = nk_ui_mute_input();
	else
		swallowed = nk_ui_swallow_click(&saved_input);

	s_link_rows = nk_ui_is_settings_menu(items, nitems);
	if (nk_ui_begin_panel(name, heading && !heading_wraps ? heading : "",
			nk_ui_hide_if_muted(nk_rect((width - panel_w) * 0.5f, (height - panel_h) * 0.5f, panel_w, panel_h), muted), flags))
	{
		nk_uint scroll_x = 0, scroll_before = 0;

		nk_window_get_scroll(s_ctx, &scroll_x, &scroll_before);
		if (refocus == NK_UI_REFOCUS_DROP && !muted)
			nk_edit_unfocus(s_ctx);		// moving off a text field stops typing into it
		if (s_item_font != &s_body_font)
			nk_style_push_font(s_ctx, &s_item_font->handle);
		nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, 1);
		if (heading_wraps)
		{
			nk_ui_title_lines(s_ctx, heading);
		}
		if (body)
			nk_ui_message_lines(s_ctx, body);
		if (s_pages.count)
		{
			int strip = nk_ui_tab_strip_rows(s_pages.count);

			nk_ui_page_strip(s_ctx);
			int more = 0;

			nk_layout_row_dynamic(s_ctx, max(column_h - (strip + 1.4f) * row_stride, row_stride), 1);
			if (nk_group_begin(s_ctx, "page", NK_WINDOW_BORDER))
			{
				nk_ui_draw_pane(s_ctx, &draw);
				more = nk_ui_has_more_below(s_ctx);
				nk_group_end(s_ctx);
			}
			nk_ui_more_row(s_ctx, more);
		}
		else if (nk_ui_tabs_active(items, nitems))
		{
			int strip = nk_ui_tab_strip_rows(nk_ui_count_tabs(items, nitems));

			nk_ui_tab_list(s_ctx, items, nitems);
			int more = 0;

			nk_layout_row_dynamic(s_ctx, max(column_h - (strip + 1.4f) * row_stride, row_stride), 1);
			if (nk_group_begin(s_ctx, "tab", NK_WINDOW_BORDER))
			{
				nk_ui_draw_pane(s_ctx, &draw);
				more = nk_ui_has_more_below(s_ctx);
				nk_group_end(s_ctx);
			}
			nk_ui_more_row(s_ctx, more);
		}
		else if (ncols > 1)
		{
			nk_layout_row_dynamic(s_ctx, column_h, ncols);
			for (c = 0; c < ncols; c++)
			{
				char group[8];

				snprintf(group, sizeof(group), "col%d", c);
				if (!nk_group_begin(s_ctx, group, NK_WINDOW_NO_SCROLLBAR))
					continue;
				nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, 1);
				nk_ui_draw_items(s_ctx, &draw, col_start[c], col_start[c + 1]);
				nk_group_end(s_ctx);
			}
			s_wheel_steps = 0;
		}
		else
		{
			nk_ui_draw_items(s_ctx, &draw, 0, nitems);
			nk_ui_more_below(s_ctx);
			if (!muted)
				nk_ui_apply_manual_scroll(scroll_x, scroll_before, 0);
		}
		if (s_item_font != &s_body_font)
			nk_style_pop_font(s_ctx);
		if (!muted)
			nk_ui_scale_grip(s_ctx);
	}
	nk_end(s_ctx);
	if (!muted)
		nk_window_set_focus(s_ctx, name);
	if (muted || swallowed)
		s_ctx->input = saved_input;
	s_dim_next = !muted;
	s_panels_pending = 1;
	s_collapsed = NULL;
}

// ==============================
// Control bindings -- the keyboard / joystick / mouse / weapon-key screens.
// One row per action, one button per binding slot, laid out in as many
// columns as the screen height needs. kconfig.c keeps the bindings and the
// capture state machine; this only draws and reports clicks.
// ==============================

#define NK_UI_BIND_MIN_SLOT_ROWS	2.0f
#define NK_UI_BIND_SLOT_ROWS 3.2f
#define NK_UI_BIND_HEAD_ROWS 2
#define NK_UI_BIND_MIN_LABEL_ROWS 6

static float nk_ui_bind_label_width(const struct nk_ui_bind_row *rows, int nrows)
{
	float widest = (float)(s_row_h * NK_UI_BIND_MIN_LABEL_ROWS);
	int i;

	for (i = 0; i < nrows; i++)
		widest = max(widest, nk_ui_text_width(&s_body_font, rows[i].label));
	return widest;
}

static int nk_ui_bind_max_slots(const struct nk_ui_bind_row *rows, int nrows)
{
	int most = 1, i;

	for (i = 0; i < nrows; i++)
		most = max(most, rows[i].nslots);
	return most;
}

// One slot: the binding it holds, or a flashing "?" while it is being set.
static int nk_ui_bind_slot(struct nk_context *ctx, const char *text, int is_current, int changing)
{
	struct nk_style_button saved = ctx->style.button;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	int clicked;

	ctx->style.button.border_color = NK_UI_ACCENT_DIM;
	ctx->style.button.normal = nk_style_item_color(nk_ui_mix(nk_ui_shade(20), NK_UI_ACCENT_DIM, 40));
	ctx->style.button.hover = nk_style_item_color(nk_ui_mix(nk_ui_shade(20), NK_UI_ACCENT_DIM, 110));
	ctx->style.button.text_normal = NK_UI_ACCENT_BRIGHT;
	if (is_current && changing)
	{
		ctx->style.button.normal = nk_style_item_color(NK_UI_ACCENT_DIM);
		text = "?";
	}
	clicked = nk_button_label(ctx, text && text[0] ? text : "--");
	ctx->style.button = saved;
	if (is_current)
		nk_stroke_rect(nk_window_get_canvas(ctx), bounds, 0, NK_UI_CURRENT_ITEM_THICKNESS, NK_UI_ACCENT_BRIGHT);
	return clicked;
}

static void nk_ui_bind_row(struct nk_context *ctx, const struct nk_ui_bind_row *row, int index,
	float label_w, float slot_w, int max_slots, int current_row, int current_slot, int changing,
	int *picked_row, int *picked_slot)
{
	int slot;

	nk_layout_row_begin(ctx, NK_STATIC, (float)s_row_h, max_slots + 1);
	nk_layout_row_push(ctx, label_w);
	nk_label(ctx, row->label, NK_TEXT_LEFT);
	for (slot = 0; slot < max_slots; slot++)
	{
		nk_layout_row_push(ctx, slot_w);
		if (slot >= row->nslots)
		{
			nk_label(ctx, "", NK_TEXT_LEFT);	// nk_spacing wraps a pushed row onto a new line
			continue;
		}
		if (nk_ui_bind_slot(ctx, row->slot[slot], index == current_row && slot == current_slot, changing)
			&& *picked_row < 0)
		{
			*picked_row = index;
			*picked_slot = slot;
		}
	}
	nk_layout_row_end(ctx);
}

static void nk_ui_bind_head(struct nk_context *ctx, const char *const *slot_names,
	float label_w, float slot_w, int max_slots)
{
	int slot;

	nk_layout_row_begin(ctx, NK_STATIC, (float)s_row_h, max_slots + 1);
	nk_layout_row_push(ctx, label_w);
	nk_label(ctx, "", NK_TEXT_LEFT);
	nk_style_push_color(ctx, &ctx->style.text.color, NK_UI_ACCENT_BRIGHT);
	for (slot = 0; slot < max_slots; slot++)
	{
		nk_layout_row_push(ctx, slot_w);
		nk_label(ctx, slot_names[slot] ? slot_names[slot] : "", NK_TEXT_CENTERED);
	}
	nk_style_pop_color(ctx);
	nk_layout_row_end(ctx);
}

// grows only: the hint text changes while capturing, the panel must not
static const void *s_bind_hint_id;
static float s_bind_hint_w;

#define NK_UI_BIND_MIN_ROWS_PER_COL 8

static int s_bind_per_col;

int nk_ui_bind_rows_per_column(void)
{
	return s_bind_per_col;
}

// SNG: a panel widened by its hint spreads the rows over the spare width
// and stretches the slots to fill what is left
static void nk_ui_bind_fill_width(float panel_w, int nrows, int max_slots, int *ncols, int *per_col, float *col_w, float *slot_w)
{
	float spacing = s_ctx->style.window.spacing.x;
	float inner = panel_w - s_ctx->style.window.padding.x * 2;
	int fit = (int)((inner + spacing) / (*col_w + spacing));
	int most = max(1, nrows / NK_UI_BIND_MIN_ROWS_PER_COL);
	float avail;

	if (fit > *ncols)
		*ncols = min(fit, max(*ncols, most));
	*per_col = (nrows + *ncols - 1) / *ncols;
	avail = (inner - spacing * (*ncols - 1)) / *ncols;
	if (max_slots > 0)
	{
		// grow to fill, or shrink so the last slot isn't cut off
		*slot_w = max(*slot_w + (avail - *col_w) / max_slots, (float)s_row_h * NK_UI_BIND_MIN_SLOT_ROWS);
		*col_w = avail;
	}
}

int nk_ui_bind_frame(const void *id, const char *title, const char *hint,
	const struct nk_ui_bind_row *rows, int nrows, const char *const *slot_names,
	int current_row, int current_slot, int changing, int *picked_row, int *picked_slot)
{
	int width = grd_curscreen->sc_w, height = grd_curscreen->sc_h;
	int layout_w = nk_ui_layout_width(grd_curscreen->sc_w, grd_curscreen->sc_h);
	float row_stride, label_w, slot_w, col_w, panel_w, panel_h, column_h;
	int max_slots, rows_per_col, ncols, per_col;
	int result = NK_UI_BIND_NONE;
	char name[24];
	int c, i;

	*picked_row = -1;
	*picked_slot = -1;
	nk_ui_init_once();
	nk_ui_sync_fonts();
	nk_ui_claim_panel(id);

	row_stride = NK_UI_ROW_HEIGHT + s_ctx->style.window.spacing.y;
	label_w = nk_ui_bind_label_width(rows, nrows);
	slot_w = (float)s_row_h * NK_UI_BIND_SLOT_ROWS;
	max_slots = nk_ui_bind_max_slots(rows, nrows);
	col_w = label_w + max_slots * (slot_w + s_ctx->style.window.spacing.x) + s_ctx->style.window.group_padding.x * 2;

	rows_per_col = (int)((height * NK_UI_MENU_MAX_HEIGHT_FRAC - NK_UI_MENU_CHROME_HEIGHT) / row_stride)
		- NK_UI_BIND_HEAD_ROWS - (slot_names ? 1 : 0);
	if (rows_per_col < 1)
		rows_per_col = 1;
	ncols = (nrows + rows_per_col - 1) / rows_per_col;
	if (ncols < 1)
		ncols = 1;
	while (ncols > 1 && ncols * col_w + s_ctx->style.window.padding.x * 2 > layout_w * NK_UI_MAX_SCREEN_FRAC)
		ncols--;
	per_col = (nrows + ncols - 1) / ncols;

	panel_w = min(ncols * col_w + s_ctx->style.window.padding.x * 2 + s_ctx->style.window.spacing.x * (ncols - 1),
		layout_w * NK_UI_MAX_SCREEN_FRAC);
	if (id != s_bind_hint_id)
		s_bind_hint_w = 0.0f;
	s_bind_hint_id = id;
	s_bind_hint_w = max(s_bind_hint_w, nk_ui_text_width(&s_body_font, hint));
	panel_w = max(panel_w, min(s_bind_hint_w + s_ctx->style.window.padding.x * 4,
		layout_w * NK_UI_MAX_SCREEN_FRAC));
	nk_ui_bind_fill_width(panel_w, nrows, max_slots, &ncols, &per_col, &col_w, &slot_w);
	s_bind_per_col = per_col;
	panel_h = nk_ui_menu_height(NK_UI_BIND_HEAD_ROWS + per_col + (slot_names ? 1 : 0), height);
	column_h = panel_h - NK_UI_MENU_CHROME_HEIGHT - NK_UI_BIND_HEAD_ROWS * row_stride
		+ s_ctx->style.window.padding.y * 2;
	if (column_h < row_stride)
		column_h = row_stride;

	snprintf(name, sizeof(name), "kc%p", id);
	if (nk_ui_begin_panel(name, title, nk_rect((width - panel_w) * 0.5f, (height - panel_h) * 0.5f, panel_w, panel_h),
			NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR))
	{
		nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, 1);
		nk_style_push_color(s_ctx, &s_ctx->style.text.color, NK_UI_ACCENT_BRIGHT);
		nk_label(s_ctx, hint, NK_TEXT_CENTERED);
		nk_style_pop_color(s_ctx);

		nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, 3);
		if (nk_button_label(s_ctx, "Done"))
			result = NK_UI_BIND_CLOSE;
		if (nk_button_label(s_ctx, "Clear Binding"))
			result = NK_UI_BIND_CLEAR;
		if (nk_button_label(s_ctx, "Restore Defaults"))
			result = NK_UI_BIND_DEFAULTS;

		nk_layout_row_dynamic(s_ctx, column_h, ncols);
		for (c = 0; c < ncols; c++)
		{
			char group[8];

			snprintf(group, sizeof(group), "kcc%d", c);
			if (!nk_group_begin(s_ctx, group, NK_WINDOW_NO_SCROLLBAR))
				continue;
			if (slot_names)
				nk_ui_bind_head(s_ctx, slot_names, label_w, slot_w, max_slots);
			for (i = c * per_col; i < (c + 1) * per_col && i < nrows; i++)
				nk_ui_bind_row(s_ctx, &rows[i], i, label_w, slot_w, max_slots,
					current_row, current_slot, changing, picked_row, picked_slot);
			nk_group_end(s_ctx);
		}
		nk_ui_scale_grip(s_ctx);
	}
	nk_end(s_ctx);
	nk_window_set_focus(s_ctx, name);
	s_dim_next = 1;
	s_panels_pending = 1;
	if (result == NK_UI_BIND_NONE && *picked_row >= 0)
		result = NK_UI_BIND_PICK;
	return result;
}

// ==============================
// Listbox renderer -- scrollable single-choice list (pilots, missions,
// demos, file browsers). Keyboard handling stays in newmenu.c.
// ==============================

#define NK_UI_LISTBOX_WIDTH_FRAC 0.55f
#define NK_UI_LISTBOX_HEIGHT_FRAC 0.8f
#define NK_UI_LISTBOX_PADDING 12
// Below this a list is quicker to read than to search.
#define NK_UI_LISTBOX_FILTER_MIN 12

// Case-insensitive substring test used by the list search box.
int nk_ui_filter_matches(const char *text, const char *filter)
{
	size_t flen;
	const char *c;

	if (!filter || !filter[0])
		return 1;
	if (!text)
		return 0;
	flen = strlen(filter);
	for (c = text; *c; c++)
		if (!d_strnicmp(c, filter, flen))
			return 1;
	return 0;
}

// Returns NK_UI_LISTBOX_ACCEPT / _CANCEL when a button (or a click on the
// already-highlighted row) ends the list, else _NONE. *citem follows clicks;
// the view scrolls only when *citem moved since *last_citem (keyboard).
// SNG: a listbox title's first line heads the window; the rest is a subtitle row
static void nk_ui_split_title(const char *title, char *head, size_t head_len, char *sub, size_t sub_len)
{
	const char *nl = title ? strchr(title, '\n') : NULL;
	size_t i, o = 0;

	snprintf(head, head_len, "%.*s", nl ? (int)(nl - title) : (int)head_len, title ? title : "");
	sub[0] = 0;
	for (i = 0; nl && nl[i] && o + 3 < sub_len; i++)
	{
		if (nl[i] != '\n')
			sub[o++] = nl[i];
		else if (o && sub[o - 1] != ' ')
			sub[o++] = ' ', sub[o++] = ' ';
	}
	while (o && sub[o - 1] == ' ')
		o--;
	sub[o] = 0;
	while (sub[0] == ' ')
		memmove(sub, sub + 1, strlen(sub));
}

int nk_ui_listbox_frame(const void *id, const char *title, char **items, int nitems, int *citem, int *last_citem, unsigned int *scroll_y, char *filter, int allow_abort, int has_focus)
{
	char head[NM_MAX_TEXT_LEN], sub[NM_MAX_TEXT_LEN];
	int width = grd_curscreen->sc_w, height = grd_curscreen->sc_h;
	int layout_w = nk_ui_layout_width(grd_curscreen->sc_w, grd_curscreen->sc_h);
	float panel_w = layout_w * NK_UI_LISTBOX_WIDTH_FRAC, panel_h = height * NK_UI_LISTBOX_HEIGHT_FRAC;
	float item_need = 0.0f;
	float list_h = panel_h - NK_UI_MENU_CHROME_HEIGHT - NK_UI_ROW_HEIGHT * (nitems >= NK_UI_LISTBOX_FILTER_MIN ? 2 : 1) - NK_UI_LISTBOX_PADDING;
	int shown = 0;
	nk_flags flags = NK_WINDOW_BORDER;
	int result = NK_UI_LISTBOX_NONE;
	char name[24];
	struct nk_input saved_input;
	int muted;
	int i;

	nk_ui_init_once();
	nk_ui_sync_fonts();
	nk_ui_claim_panel(id);
	nk_ui_split_title(title, head, sizeof(head), sub, sizeof(sub));
	if (sub[0])
		list_h -= NK_UI_ROW_HEIGHT + s_ctx->style.window.spacing.y;
	for (i = 0; i < nitems; i++)
		item_need = max(item_need, nk_ui_text_width(&s_body_font, items[i]));
	panel_w = min(max(panel_w, item_need + s_row_h * 3 + s_ctx->style.window.padding.x * 2), layout_w * NK_UI_MAX_SCREEN_FRAC);
	if (head[0])
		flags |= NK_WINDOW_TITLE;
	if (!has_focus || s_drawing_underneath)
		flags |= NK_WINDOW_NO_INPUT;
	snprintf(name, sizeof(name), "lb%p", id);
	muted = !has_focus || s_drawing_underneath;
	if (muted)
		saved_input = nk_ui_mute_input();

	if (nk_ui_begin_panel(name, head,
			nk_ui_hide_if_muted(nk_rect((width - panel_w) * 0.5f, (height - panel_h) * 0.5f, panel_w, panel_h), muted), flags))
	{
		float stride = NK_UI_ROW_HEIGHT + s_ctx->style.window.spacing.y;
		float row_top;

		if (sub[0])
		{
			nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, 1);
			nk_style_push_color(s_ctx, &s_ctx->style.text.color, NK_UI_ACCENT_BRIGHT);
			nk_label(s_ctx, sub, NK_TEXT_LEFT);
			nk_style_pop_color(s_ctx);
		}

		for (i = 0; i < nitems && i < *citem; i++)
			if (nk_ui_filter_matches(items[i], filter))
				shown++;
		row_top = shown * stride;

		if (nitems >= NK_UI_LISTBOX_FILTER_MIN)
		{
			nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, 1);
			if (has_focus && !s_drawing_underneath)
				nk_edit_focus(s_ctx, NK_EDIT_FIELD);
			nk_edit_string_zero_terminated(s_ctx, NK_EDIT_FIELD, filter, NK_UI_FILTER_LEN, nk_filter_default);
		}

		if (*citem != *last_citem && *citem >= 0)
		{
			if (row_top < *scroll_y)
				*scroll_y = (unsigned int)row_top;
			else if (row_top + NK_UI_ROW_HEIGHT > *scroll_y + list_h)
				*scroll_y = (unsigned int)(row_top + NK_UI_ROW_HEIGHT - list_h);
		}
		*last_citem = *citem;

		unsigned int scroll_before = *scroll_y;

		nk_layout_row_dynamic(s_ctx, list_h, 1);
		if (nk_group_scrolled_offset_begin(s_ctx, &(nk_uint){0}, (nk_uint *)scroll_y, "items", NK_WINDOW_BORDER))
		{
			nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, 1);
			for (i = 0; i < nitems; i++)
			{
				nk_bool was_selected;

				if (!nk_ui_filter_matches(items[i], filter))
					continue;
				was_selected = (i == *citem) ? nk_true : nk_false;
				nk_bool now_selected = nk_select_label(s_ctx, items[i], NK_TEXT_LEFT, was_selected);

				if (now_selected && !was_selected)
				{
					*citem = i;
					*last_citem = i;
				}
				else if (was_selected && !now_selected)
				{
					*citem = i;
					result = NK_UI_LISTBOX_ACCEPT;
				}
			}
			nk_group_scrolled_end(s_ctx);
		}
		if (!muted && s_wheel_steps)
		{
			float content_h = nitems * stride;
			float max_scroll = content_h > list_h ? content_h - list_h : 0.0f;
			float wanted = (float)*scroll_y + s_wheel_steps * NK_UI_SCROLL_ROWS_PER_STEP * stride;

			if (*scroll_y == scroll_before)
				*scroll_y = (unsigned int)(wanted < 0.0f ? 0.0f : (wanted > max_scroll ? max_scroll : wanted));
			s_wheel_steps = 0;
		}

		nk_layout_row_dynamic(s_ctx, NK_UI_ROW_HEIGHT, allow_abort ? 2 : 1);
		if (nk_button_label(s_ctx, "Select") && *citem >= 0)
			result = NK_UI_LISTBOX_ACCEPT;
		if (allow_abort && nk_button_label(s_ctx, "Cancel"))
			result = NK_UI_LISTBOX_CANCEL;
		if (!muted)
			nk_ui_scale_grip(s_ctx);
	}
	nk_end(s_ctx);
	if (!muted)
		nk_window_set_focus(s_ctx, name);
	if (muted)
		s_ctx->input = saved_input;
	s_dim_next = !muted;
	s_panels_pending = 1;
	return result;
}

// Presents every panel built since the last flush. Called once per frame by
// the window system, after all windows have drawn.
void nk_ui_flush(void)
{
	s_frame_panel_count = 0;
	if (!s_panels_pending)
		return;
	s_panels_pending = 0;
	nk_ui_render(NK_ANTI_ALIASING_ON, grd_curscreen->sc_w, grd_curscreen->sc_h);
}

// ==============================
// Screenshot browser -- the shots PrintScreen writes into SCRNS_DIR, as a
// list with a preview of the one in hand. Only the selected shot is decoded
// and uploaded: a full-resolution grab is several megabytes, so holding a
// whole directory of them at once is not worth the preview it buys.
// ==============================

#define NK_UI_SHOTS_MAX 512
#define NK_UI_SHOT_NAME_LEN 64
// Leaves the list its own share of the panel; the rest previews the shot.
#define NK_UI_SHOTS_LIST_FRAC 0.32f

struct nk_ui_shots
{
	char (*names)[NK_UI_SHOT_NAME_LEN];
	int count;
	int selected;
	int shown;		// which shot the texture holds, or -1
	GLuint tex;
	int tex_w, tex_h;
	int running;
	int game_art;	// listing the PCX art inside the HOG instead of SCRNS_DIR
};

#define NK_UI_GAME_ART_PREFIX "pcx:"

static int nk_ui_shot_is_image(const char *name, int game_art)
{
	const char *dot = strrchr(name, '.');

	if (game_art)
		return dot && !strcasecmp(dot, ".pcx");
	return dot && (!strcasecmp(dot, ".png") || !strcasecmp(dot, ".tga"));
}

// Newest first: the shots are numbered in the order they were taken, so
// their names sort the same way.
static int nk_ui_shot_name_cmp(const void *a, const void *b)
{
	return strcasecmp((const char *)b, (const char *)a);
}

static int nk_ui_art_name_cmp(const void *a, const void *b)
{
	return strcasecmp((const char *)a, (const char *)b);
}

static void nk_ui_shots_scan(struct nk_ui_shots *s)
{
	char **found = PHYSFS_enumerateFiles(s->game_art ? "" : SCRNS_DIR);
	char **f;

	s->count = 0;
	if (!found)
		return;
	for (f = found; *f && s->count < NK_UI_SHOTS_MAX; f++)
	{
		if (!nk_ui_shot_is_image(*f, s->game_art))
			continue;
		strncpy(s->names[s->count], *f, NK_UI_SHOT_NAME_LEN - 1);
		s->names[s->count][NK_UI_SHOT_NAME_LEN - 1] = '\0';
		s->count++;
	}
	PHYSFS_freeList(found);
	if (s->count > 1)
		qsort(s->names, s->count, NK_UI_SHOT_NAME_LEN, s->game_art ? nk_ui_art_name_cmp : nk_ui_shot_name_cmp);
}

static void nk_ui_shots_drop_texture(struct nk_ui_shots *s)
{
	if (s->tex)
		glDeleteTextures(1, &s->tex);
	s->tex = 0;
	s->shown = -1;
}

// Uploads `pixels` (w*h, RGB or RGBA, top row first) as a new texture.
static GLuint nk_ui_make_texture(const ubyte *pixels, int w, int h, int channels)
{
	GLenum format = channels == 4 ? GL_RGBA : GL_RGB;
	GLuint tex;

	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, (GLint)format, (GLsizei)w, (GLsizei)h, 0, format, GL_UNSIGNED_BYTE, pixels);
	glBindTexture(GL_TEXTURE_2D, 0);
	return tex;
}

static void nk_ui_shots_upload(struct nk_ui_shots *s, const ubyte *pixels, int w, int h, int channels)
{
	s->tex = nk_ui_make_texture(pixels, w, h, channels);
	s->tex_w = w;
	s->tex_h = h;
}

static void nk_ui_shot_load(struct nk_ui_shots *s, const char *path)
{
	int w, h, channels;
	ubyte *pixels = shotimg_decode(path, &w, &h, &channels);

	if (!pixels)
		return;
	nk_ui_shots_upload(s, pixels, w, h, channels);
	d_free(pixels);
}

static void nk_ui_shots_load(struct nk_ui_shots *s, int index)
{
	char path[sizeof(SCRNS_DIR) + NK_UI_SHOT_NAME_LEN];

	nk_ui_shots_drop_texture(s);
	s->shown = index;	// a shot that will not decode is not retried every frame
	if (index < 0 || index >= s->count)
		return;

	snprintf(path, sizeof(path), "%s%s", s->game_art ? "" : SCRNS_DIR, s->names[index]);
	nk_ui_shot_load(s, path);
}

// Centres the shot in `avail` at its own aspect, never upscaling past it.
static void nk_ui_shot_preview(struct nk_context *ctx, struct nk_ui_shots *s, struct nk_rect avail)
{
	float scale, w, h;

	if (!s->tex || s->tex_w < 1 || s->tex_h < 1)
	{
		nk_layout_row_dynamic(ctx, avail.h, 1);
		nk_label(ctx, s->count ? "Cannot read this shot" : "No screenshots yet", NK_TEXT_CENTERED);
		return;
	}

	scale = min(avail.w / s->tex_w, avail.h / s->tex_h);
	if (scale > 1.0f)
		scale = 1.0f;
	w = s->tex_w * scale;
	h = s->tex_h * scale;

	nk_layout_row_begin(ctx, NK_STATIC, h, 2);
	nk_layout_row_push(ctx, (avail.w - w) * 0.5f);
	nk_spacing(ctx, 1);
	nk_layout_row_push(ctx, w);
	nk_image(ctx, nk_image_id((int)s->tex));
	nk_layout_row_end(ctx);
}

static void nk_ui_shot_config_value(const struct nk_ui_shots *s, char *out, size_t size)
{
	snprintf(out, size, "%s%s", s->game_art ? NK_UI_GAME_ART_PREFIX : "", s->names[s->selected]);
}

static int nk_ui_shot_is_background(const struct nk_ui_shots *s)
{
	char value[MENU_BACKGROUND_LEN];

	if (!s->count)
		return 0;
	nk_ui_shot_config_value(s, value, sizeof(value));
	return !strcmp(GameCfg.MenuBackground, value);
}

// Opens on the picture already in use, so it is easy to see which one that is.
static void nk_ui_shots_select_current(struct nk_ui_shots *s)
{
	int i;

	for (i = 0; i < s->count; i++)
	{
		s->selected = i;
		if (nk_ui_shot_is_background(s))
			return;
	}
	s->selected = 0;
}

static void nk_ui_shots_switch_source(struct nk_ui_shots *s)
{
	s->game_art = !s->game_art;
	s->selected = 0;
	nk_ui_shots_drop_texture(s);
	nk_ui_shots_scan(s);
}

// Picking the current background again puts the stock one back.
static void nk_ui_shots_background_button(struct nk_context *ctx, struct nk_ui_shots *s)
{
	int is_current = nk_ui_shot_is_background(s);

	if (!s->count)
	{
		nk_spacing(ctx, 1);
		return;
	}
	if (!nk_button_label(ctx, is_current ? "Use default background" : "Set as menu background"))
		return;
	if (is_current)
		snprintf(GameCfg.MenuBackground, sizeof(GameCfg.MenuBackground), "%s", MENU_BACKGROUND_DEFAULT);
	else
		nk_ui_shot_config_value(s, GameCfg.MenuBackground, sizeof(GameCfg.MenuBackground));
}

static void nk_ui_build_shots(struct nk_context *ctx, void *userdata)
{
	struct nk_ui_shots *s = (struct nk_ui_shots *)userdata;
	struct nk_rect region = nk_window_get_content_region(ctx);

	float list_w = region.w * NK_UI_SHOTS_LIST_FRAC;
	float body_h = region.h - NK_UI_ROW_HEIGHT * 3;
	int i;

	nk_ui_step_selection(&s->selected, s->count);
	if (body_h < NK_UI_ROW_HEIGHT)
		body_h = NK_UI_ROW_HEIGHT;

	nk_layout_row_begin(ctx, NK_STATIC, body_h, 2);
	nk_layout_row_push(ctx, list_w);
	if (nk_group_begin(ctx, "shotlist", NK_WINDOW_BORDER))
	{
		nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
		for (i = 0; i < s->count; i++)
		{
			nk_bool chosen = i == s->selected;

			if (nk_selectable_label(ctx, s->names[i], NK_TEXT_LEFT, &chosen) && chosen)
				s->selected = i;
		}
		if (!s->count)
			nk_label(ctx, "empty", NK_TEXT_LEFT);
		nk_group_end(ctx);
	}
	nk_layout_row_push(ctx, region.w - list_w - ctx->style.window.spacing.x);
	if (nk_group_begin(ctx, "shotview", NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR))
	{
		struct nk_rect avail = nk_window_get_content_region(ctx);

		if (s->shown != s->selected)
			nk_ui_shots_load(s, s->selected);
		nk_ui_shot_preview(ctx, s, avail);
		nk_group_end(ctx);
	}
	nk_layout_row_end(ctx);

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	if (s->count)
	{
		char detail[NK_UI_SHOT_NAME_LEN + 32];

		snprintf(detail, sizeof(detail), "%s  (%d of %d)", s->names[s->selected], s->selected + 1, s->count);
		nk_label(ctx, detail, NK_TEXT_LEFT);
	}
	else
		nk_label(ctx, s->game_art ? "no game art found" : SCRNS_DIR " is empty", NK_TEXT_LEFT);
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 3);
	if (nk_button_label(ctx, s->game_art ? "Show screenshots" : "Show game art"))
		nk_ui_shots_switch_source(s);
	nk_ui_shots_background_button(ctx, s);
	if (nk_button_label(ctx, "Close"))
		s->running = 0;
}

// The main menu backdrop is drawn as an RGB texture rather than through the
// 8-bit palette, so a picture never changes the colours the game's text uses.
static struct
{
	GLuint tex;
	char loaded[MENU_BACKGROUND_LEN];	// config value the texture was made from
} s_backdrop;

extern const unsigned char menu_backdrop_png[];
extern const unsigned int menu_backdrop_png_len;

static void nk_ui_backdrop_load(void)
{
	char path[sizeof(SCRNS_DIR) + MENU_BACKGROUND_LEN];
	const char *value = GameCfg.MenuBackground;
	int w, h, channels;
	ubyte *pixels;

	if (s_backdrop.tex)
		glDeleteTextures(1, &s_backdrop.tex);
	s_backdrop.tex = 0;
	snprintf(s_backdrop.loaded, sizeof(s_backdrop.loaded), "%s", value);
	if (!value[0])
		return;

	if (!strncmp(value, NK_UI_GAME_ART_PREFIX, strlen(NK_UI_GAME_ART_PREFIX)))
		snprintf(path, sizeof(path), "%s", value + strlen(NK_UI_GAME_ART_PREFIX));
	else
		snprintf(path, sizeof(path), "%s%s", SCRNS_DIR, value);
	pixels = shotimg_decode(path, &w, &h, &channels);
	// the default art lives in the hi-res pack; carry our own copy
	if (!pixels)
		pixels = shotimg_decode_memory(menu_backdrop_png, menu_backdrop_png_len, &w, &h, &channels);
	if (!pixels)
		pixels = shotimg_decode(Menu_pcx_name, &w, &h, &channels);
	if (!pixels)
		return;
	s_backdrop.tex = nk_ui_make_texture(pixels, w, h, channels);
	d_free(pixels);
}

// Draws `tex` over a rectangle given as fractions of the screen (y down).
static void nk_ui_draw_quad(GLuint tex, float x0, float y0, float x1, float y1, int blend)
{
	const GLfloat vertices[] = { x0, 1 - y0, x1, 1 - y0, x1, 1 - y1, x0, 1 - y1 };
	static const GLfloat texcoords[] = { 0, 0, 1, 0, 1, 1, 0, 1 };
	static const GLfloat colors[] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };

	if (blend)
	{
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}
	else
		glDisable(GL_BLEND);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, tex);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, vertices);
	glColorPointer(4, GL_FLOAT, 0, colors);
	glTexCoordPointer(2, GL_FLOAT, 0, texcoords);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glBindTexture(GL_TEXTURE_2D, 0);
	glEnable(GL_BLEND);
}

// Returns 1 when a picture was drawn, 0 to let the stock background show.
int nk_ui_draw_backdrop(void)
{
	nk_ui_sync_context();
	// A rebuilt GL context leaves the id valid-looking but unusable, and it
	// samples solid white -- ask GL rather than guess when that happened.
	if (strcmp(s_backdrop.loaded, GameCfg.MenuBackground)
		|| (s_backdrop.tex && !glIsTexture(s_backdrop.tex)))
		nk_ui_backdrop_load();
	if (!s_backdrop.tex)
		return 0;
	nk_ui_draw_quad(s_backdrop.tex, 0, 0, 1, 1, 0);
	return 1;
}

// The logo above the main menu. Its PNG is compiled in (menu_logo_data.c).
extern const unsigned char menu_logo_png[];
extern const unsigned int menu_logo_png_len;

#define NK_UI_LOGO_WIDTH_FRAC 0.36f
// Gap between the logo and the menu text below it.
#define NK_UI_LOGO_GAP_FRAC 0.02f
#define NK_UI_LOGO_MIN_TOP_FRAC 0.02f
// Gap between the letters and the version line sitting under them.
#define NK_UI_LOGO_VERSION_GAP_FRAC 0.008f
// Where the letters end inside the logo picture, as a fraction of its
// height; the rest is transparent padding the version line tucks into.
#define NK_UI_LOGO_LETTERS_BOTTOM_FRAC 0.73f
// Where the first letter starts, as a fraction of the picture's width, so
// the version line can line up with the letters rather than the padding.
#define NK_UI_LOGO_LETTERS_LEFT_FRAC 0.012f

#define NK_UI_LAVA_FRAMES 4
#define NK_UI_LAVA_TILE 64
#define NK_UI_LAVA_SCALE 2	// logo pixels per lava pixel
#define NK_UI_LAVA_FRAME_MS 150
#define NK_UI_LAVA_SAT_FLOOR 50	// below this the pixel is shadow, not letter
#define NK_UI_LAVA_SAT_RAMP 60
#define NK_UI_SHADOW_TOP_RGB { 120, 10, 0 }
#define NK_UI_SHADOW_BOTTOM_RGB { 255, 100, 10 }
#define NK_UI_SHADOW_DARKEN 150	// of 256; keeps the bevel below the lava

extern const unsigned char menu_lava_rgb[];

static GLuint s_logo_tex[NK_UI_LAVA_FRAMES];
static float s_logo_aspect;	// width / height
static int s_logo_tried;

static void nk_ui_logo_drop(void)
{
	int f;

	for (f = 0; f < NK_UI_LAVA_FRAMES; f++)
	{
		if (s_logo_tex[f])
			glDeleteTextures(1, &s_logo_tex[f]);
		s_logo_tex[f] = 0;
	}
}

// Letter bodies are saturated orange; the bevel shadow is grey.
static int nk_ui_logo_body_weight(const ubyte *px)
{
	int hi = max(px[0], max(px[1], px[2]));
	int lo = min(px[0], min(px[1], px[2]));
	int sat = hi ? (hi - lo) * 255 / hi : 0;

	return max(0, min(256, (sat - NK_UI_LAVA_SAT_FLOOR) * 256 / NK_UI_LAVA_SAT_RAMP));
}

// The bevel shadow, recoloured: red at the top of the logo to orange at the
// bottom, still darkened by the original grey so its depth survives.
static int nk_ui_logo_shadow_channel(int top, int bottom, int y, int h, int grey)
{
	int gradient = top + (bottom - top) * y / h;

	return gradient * grey * NK_UI_SHADOW_DARKEN / (255 * 256) * 2;
}

// Replaces the letter bodies with one lava frame, keeping the logo's own
// shading so the bevel still reads.
static void nk_ui_logo_paint_lava(ubyte *out, const ubyte *logo, int w, int h, int frame)
{
	const ubyte *lava = menu_lava_rgb + frame * NK_UI_LAVA_TILE * NK_UI_LAVA_TILE * 3;
	static const int shadow_top[3] = NK_UI_SHADOW_TOP_RGB;
	static const int shadow_bottom[3] = NK_UI_SHADOW_BOTTOM_RGB;
	int x, y, c;

	for (y = 0; y < h; y++)
	{
		for (x = 0; x < w; x++)
		{
			const ubyte *src = logo + (y * w + x) * 4;
			ubyte *dst = out + (y * w + x) * 4;
			int weight = nk_ui_logo_body_weight(src);
			int luma = (src[0] * 3 + src[1] * 6 + src[2]) / 10;
			int shade = 180 + luma;
			const ubyte *tex = lava + (((y / NK_UI_LAVA_SCALE) % NK_UI_LAVA_TILE) * NK_UI_LAVA_TILE
				+ (x / NK_UI_LAVA_SCALE) % NK_UI_LAVA_TILE) * 3;

			for (c = 0; c < 3; c++)
			{
				int lit = min(255, tex[c] * shade / 256);
				int shadow = min(255, nk_ui_logo_shadow_channel(shadow_top[c], shadow_bottom[c], y, h, luma));

				dst[c] = (ubyte)((shadow * (256 - weight) + lit * weight) / 256);
			}
			dst[3] = src[3];
		}
	}
}

static void nk_ui_logo_load(void)
{
	int w, h, channels, f;
	ubyte *pixels = shotimg_decode_memory(menu_logo_png, menu_logo_png_len, &w, &h, &channels);
	ubyte *frame_px;

	s_logo_tried = 1;
	nk_ui_logo_drop();
	if (!pixels)
		return;
	frame_px = d_malloc((size_t)w * h * 4);
	if (!frame_px || channels != 4)
	{
		d_free(frame_px);
		d_free(pixels);
		return;
	}
	for (f = 0; f < NK_UI_LAVA_FRAMES; f++)
	{
		nk_ui_logo_paint_lava(frame_px, pixels, w, h, f);
		s_logo_tex[f] = nk_ui_make_texture(frame_px, w, h, 4);
	}
	s_logo_aspect = (float)w / h;
	d_free(frame_px);
	d_free(pixels);
}

// The build's own version line, centred under the logo in the plain game
// font. Fixed red rather than a palette entry: the menu background is a
// player-chosen image, and its palette would otherwise tint this.
#define NK_UI_VERSION_RED { 1.0f, 0.12f, 0.1f, 1.0f }

// What the version line needs under the logo: its own height plus the gap.
static float nk_ui_logo_version_height(void)
{
	if (!s_body_font.ready)
		return 0.0f;
	return (float)s_body_font.src_h * s_body_font.scale + (float)SHEIGHT * NK_UI_LOGO_VERSION_GAP_FRAC;
}

// How much of that the logo picture's own padding already covers.
static float nk_ui_logo_version_reserve(float logo_h)
{
	float uncovered = nk_ui_logo_version_height() - logo_h * (1.0f - NK_UI_LOGO_LETTERS_BOTTOM_FRAC);

	return uncovered > 0.0f ? uncovered : 0.0f;
}

// One glyph of the baked menu font, tinted `color`, at pixel position (x, y).
static void nk_ui_draw_glyph(const struct nk_ui_font *font, int index, float x, float y, const GLfloat *color)
{
	const struct nk_ui_glyph *g = &font->glyph[index];
	float w = g->w * font->scale, h = font->src_h * font->scale;
	float x0 = x / SWIDTH, x1 = (x + w) / SWIDTH;
	float y0 = 1 - y / SHEIGHT, y1 = 1 - (y + h) / SHEIGHT;
	float u0 = (float)g->x / font->atlas_w, u1 = (float)(g->x + g->w) / font->atlas_w;
	float v0 = (float)g->y / font->atlas_h, v1 = (float)(g->y + font->src_h) / font->atlas_h;
	const GLfloat vertices[] = { x0, y0, x1, y0, x1, y1, x0, y1 };
	const GLfloat texcoords[] = { u0, v0, u1, v0, u1, v1, u0, v1 };
	const GLfloat colors[] = { color[0], color[1], color[2], color[3], color[0], color[1], color[2], color[3],
		color[0], color[1], color[2], color[3], color[0], color[1], color[2], color[3] };

	glVertexPointer(2, GL_FLOAT, 0, vertices);
	glColorPointer(4, GL_FLOAT, 0, colors);
	glTexCoordPointer(2, GL_FLOAT, 0, texcoords);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
}

// Menu-font text in a fixed red, as textured quads: the game's palette-
// indexed text would be tinted by whatever palette the chosen menu
// background loaded. Left edge at `left_px`.
static void nk_ui_draw_red_text(const char *text, float left_px, float top_px)
{
	static const GLfloat red[] = NK_UI_VERSION_RED;
	const struct nk_ui_font *font = &s_body_font;
	const char *c;
	float x;

	if (!font->ready)
		return;
	x = left_px;

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, font->tex);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	for (c = text; *c; c++)
	{
		int index = nk_ui_font_glyph_index(font, (nk_rune)(unsigned char)*c);

		if (index < 0)
			continue;
		nk_ui_draw_glyph(font, index, x, top_px, red);
		x += font->glyph[index].w * font->scale;
	}
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glBindTexture(GL_TEXTURE_2D, 0);
}

// Forgets every texture id without deleting it; see nk_ui_sync_context().
static void nk_ui_forget_textures(void)
{
	int f;

	s_body_font.tex = s_head_font.tex = s_title_font.tex = 0;
	s_body_font.ready = s_head_font.ready = s_title_font.ready = 0;
	s_white_tex = 0;
	s_backdrop.tex = 0;
	s_backdrop.loaded[0] = '\0';
	for (f = 0; f < NK_UI_LAVA_FRAMES; f++)
		s_logo_tex[f] = 0;
	s_logo_tried = 0;
}

static void nk_ui_draw_logo_version(float left_px, float top_px)
{
	nk_ui_draw_red_text(DESCENT_VERSION, left_px, top_px);
}

// The copyright line, centred along the bottom edge of the menu screen.
void nk_ui_draw_copyright(const char *text)
{
	nk_ui_init_once();
	nk_ui_sync_context();
	nk_ui_sync_fonts();
	if (!s_body_font.ready)
		return;
	nk_ui_draw_red_text(text, ((float)SWIDTH - nk_ui_text_width(&s_body_font, text)) * 0.5f,
		(float)SHEIGHT - s_body_font.src_h * s_body_font.scale * 2.0f);
}

// Draws the logo resting just above `menu_top_px`, left edge at `left_px`.
void nk_ui_draw_menu_logo(float left_px, float menu_top_px)
{
	float screen_w = (float)SWIDTH, screen_h = (float)SHEIGHT;
	float min_top = screen_h * NK_UI_LOGO_MIN_TOP_FRAC;
	float w = (float)nk_ui_layout_width(SWIDTH, SHEIGHT) * NK_UI_LOGO_WIDTH_FRAC;
	float h, top, version_h;

	nk_ui_init_once();
	nk_ui_sync_context();
	nk_ui_sync_fonts();
	if (!s_logo_tried || (s_logo_tex[0] && !glIsTexture(s_logo_tex[0])))
		nk_ui_logo_load();
	if (!s_logo_tex[0])
		return;

	h = w / s_logo_aspect;
	version_h = nk_ui_logo_version_reserve(h);
	top = menu_top_px - screen_h * NK_UI_LOGO_GAP_FRAC - version_h - h;
	// Shrink rather than run off the top when the menu sits high.
	if (top < min_top)
	{
		h = menu_top_px - screen_h * NK_UI_LOGO_GAP_FRAC - version_h - min_top;
		version_h = nk_ui_logo_version_reserve(h);
		h = menu_top_px - screen_h * NK_UI_LOGO_GAP_FRAC - version_h - min_top;
		if (h <= 0)
			return;
		w = h * s_logo_aspect;
		top = min_top;
	}
	nk_ui_draw_logo_version(left_px + w * NK_UI_LOGO_LETTERS_LEFT_FRAC, top + h * NK_UI_LOGO_LETTERS_BOTTOM_FRAC + screen_h * NK_UI_LOGO_VERSION_GAP_FRAC);
	nk_ui_draw_quad(s_logo_tex[(SDL_GetTicks() / NK_UI_LAVA_FRAME_MS) % NK_UI_LAVA_FRAMES], left_px / screen_w, top / screen_h, (left_px + w) / screen_w, (top + h) / screen_h, 1);
}

void nk_ui_screenshots(void)
{
	struct nk_ui_shots s;

	nk_ui_init_once();
	memset(&s, 0, sizeof(s));
	s.shown = -1;
	s.running = 1;
	s.names = d_malloc(sizeof(*s.names) * NK_UI_SHOTS_MAX);
	if (!s.names)
		return;

	s.game_art = !strncmp(GameCfg.MenuBackground, NK_UI_GAME_ART_PREFIX, strlen(NK_UI_GAME_ART_PREFIX));
	nk_ui_shots_scan(&s);
	nk_ui_shots_select_current(&s);
	while (s.running)
	{
		if (!nk_ui_frame("Screenshots", nk_vec2(0.8f, 0.8f), nk_ui_build_shots, &s))
			break;
	}

	nk_ui_shots_drop_texture(&s);
	d_free(s.names);
}

// ==============================
// Menu Size: everything the corner grip does, and finer
// ==============================

static void nk_ui_pct_slider(struct nk_context *ctx, const char *label, int *field, int lo, int hi, int step)
{
	int v = clamp_pct(*field, lo, hi);

	nk_labelf(ctx, NK_TEXT_LEFT, "%s: %d%%", label, v);
	nk_ui_slider_int(ctx, lo, &v, hi, step);
	*field = v;
}

static void nk_ui_build_scale_presets(struct nk_context *ctx)
{
	int i;
	char label[16];

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, NUM_SCALE_PRESETS);
	for (i = 0; i < NUM_SCALE_PRESETS; i++)
	{
		snprintf(label, sizeof(label), "GUI %d", i + 1);
		if (nk_button_label(ctx, label))
			GameCfg.UiScale = Scale_presets[i];
	}
}

static void nk_ui_reset_menu_size(void)
{
	GameCfg.UiScale = UI_STOCK;
	GameCfg.UiTextScale = UI_STOCK;
	GameCfg.UiRowSpacing = UI_STOCK;
	GameCfg.UiPanelWidth = UI_STOCK;
	GameCfg.UiWideLayout = UI_STOCK;
	GameCfg.UiFitMenus = 1;
	GameCfg.UiTabs = 1;
}

static void nk_ui_build_menu_size(struct nk_context *ctx, void *userdata)
{
	int *running = (int *)userdata;
	nk_bool fit = GameCfg.UiFitMenus != 0;

	nk_ui_section(ctx, "OVERALL SIZE");
	nk_ui_build_scale_presets(ctx);
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_ui_pct_slider(ctx, "Size", &GameCfg.UiScale, NK_UI_SCALE_MIN, NK_UI_SCALE_MAX, 5);
	nk_label(ctx, "Tip: drag the corner of any menu to resize.", NK_TEXT_LEFT);

	nk_ui_section(ctx, "FINE TUNING");
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 1);
	nk_ui_pct_slider(ctx, "Text size", &GameCfg.UiTextScale, UI_TEXT_MIN, UI_TEXT_MAX, 5);
	nk_ui_pct_slider(ctx, "Row spacing", &GameCfg.UiRowSpacing, UI_ROWS_MIN, UI_ROWS_MAX, 10);
	nk_ui_pct_slider(ctx, "Panel width", &GameCfg.UiPanelWidth, UI_WIDTH_MIN, UI_WIDTH_MAX, 5);
	nk_ui_pct_slider(ctx, "Ultrawide spread", &GameCfg.UiWideLayout, UI_WIDE_MIN, UI_WIDE_MAX, 10);
	nk_checkbox_label(ctx, "Shrink tall menus to fit the screen", &fit);
	GameCfg.UiFitMenus = fit;
	{
		nk_bool tabs = GameCfg.UiTabs != 0;

		nk_checkbox_label(ctx, "Menu sections as tabs (Tab key switches)", &tabs);
		GameCfg.UiTabs = tabs;
	}

	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 2);
	if (nk_button_label(ctx, "Reset"))
		nk_ui_reset_menu_size();
	if (nk_button_label(ctx, "Done") || nk_ui_take_enter())
		*running = 0;
}

// ==============================
// Controller menu buttons: kept in descent.cfg, not the pilot file
// ==============================

#define PAD_BUTTON_NAMES 11
static const char *const Xbox_button_names[PAD_BUTTON_NAMES] = { "A", "B", "X", "Y", "LB", "RB", "Back", "Start", "Guide", "L-Stick", "R-Stick" };

static void nk_ui_pad_button_name(char *out, size_t size, int button)
{
	if (button < 0)
		snprintf(out, size, "--");
	else if (nk_ui_pad_style() == PAD_STYLE_XBOX && button < PAD_BUTTON_NAMES)
		snprintf(out, size, "%s  (button %d)", Xbox_button_names[button], button);
	else
		snprintf(out, size, "Button %d", button);
}

static int s_pad_binding;	// waiting for the game-menu button

static void nk_ui_build_pad_buttons(struct nk_context *ctx, void *userdata)
{
	static const float split[] = { 0.36f, 0.40f, 0.24f };
	int *running = (int *)userdata;
	int caught = event_pad_captured();
	char text[40];

	if (s_pad_binding && caught >= 0)
	{
		GameCfg.PadPause = caught;
		s_pad_binding = 0;
	}
	nk_layout_row_dynamic(ctx, NK_UI_ROW_HEIGHT, 2);
	if (nk_button_label(ctx, "Done"))
		*running = 0;
	if (nk_button_label(ctx, "Restore default"))
		GameCfg.PadPause = PAD_PAUSE_DEFAULT;
	nk_layout_row(ctx, NK_DYNAMIC, NK_UI_ROW_HEIGHT, 3, split);
	nk_label(ctx, "Game menu (Esc)", NK_TEXT_LEFT);
	if (s_pad_binding)
		snprintf(text, sizeof(text), "Press a button...");
	else
		nk_ui_pad_button_name(text, sizeof(text), GameCfg.PadPause);
	nk_label(ctx, text, NK_TEXT_CENTERED);
	if (nk_button_label(ctx, s_pad_binding ? "Cancel" : "Change"))
	{
		s_pad_binding = !s_pad_binding;
		if (s_pad_binding)
			event_pad_capture_begin();
		else
			event_pad_capture_end();
	}
}

void nk_ui_pad_buttons_menu(void)
{
	int running = 1;

	nk_ui_init_once();
	s_pad_binding = 0;
	while (running)
		if (!nk_ui_frame("Controller", nk_vec2(0.5f, 0.3f), nk_ui_build_pad_buttons, &running))
			break;
	event_pad_capture_end();
	s_pad_binding = 0;
	WriteConfigFile();
}

void nk_ui_menu_size(void)
{
	int running = 1;

	nk_ui_init_once();
	while (running)
	{
		if (!nk_ui_frame("Menu Size", nk_vec2(0.45f, 0.6f), nk_ui_build_menu_size, &running))
			break;
	}
	WriteConfigFile();
}
