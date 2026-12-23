/*
 * atlas.h - What the desktop's files share: colours, the drawing helpers
 * and click boxes (atlas.c), the windows (wm.c), the assistant (panel.c),
 * the file editor (edit.c), Files (files.c), Settings (settings.c), Git (repo.c), the
 * icons (icons.c) and the first start (setup.c). The desktop is laid out
 * as BeOS was (title tabs, the Deskbar, workspaces) in SIEOS's colours
 * (docs/desktop.md); the program is /bin/atlas.
 *
 * Part of SIEOS. (c) Olivier Moulin. SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once
#include "mk.h"
#include "draw.h"

/* Colours: the look's palette (draw.c): glass over a navy desk lit by
 * blue glows: clear glass with white text (the bars, a window's frame),
 * milky glass with dark text (menus, cards), light panels, one amber
 * accent (the tab). */
#define C_BG     pal[PAL_BG]          /* the desk's middle (dl_desk draws the desk) */
#define C_GLASS  pal[PAL_GLASS]       /* a menu, a card: milky glass (fills only), dark text on it */
#define C_CLEAR  pal[PAL_CLEAR]       /* the bars, a window's frame: clear glass, white text on it */
#define C_GTXT   pal[PAL_GTXT]        /* text on clear glass, */
#define C_GDIM   pal[PAL_GDIM]        /* and less of it */
#define C_GLINE  pal[PAL_GLINE]       /* a line on clear glass (see-through) */
#define C_WASH   pal[PAL_WASH]        /* the chosen row on clear glass (see-through) */
#define C_CELL   pal[PAL_CELL]        /* a cell on clear glass (see-through) */
#define C_SMOKE  pal[PAL_SMOKE]       /* a terminal: dark smoked glass, */
#define C_SMOKEFG pal[PAL_SMOKEFG]    /* its text */
#define C_LINE   pal[PAL_LINE]        /* their edge */
#define C_ACC    pal[PAL_ACC]         /* focus, the current workspace, buttons that matter */
#define C_TXT    pal[PAL_TXT]
#define C_DIM    pal[PAL_DIM]
#define C_BAR    pal[PAL_BAR]         /* the chosen row, separators */
#define C_TERM   pal[PAL_TERM]        /* a terminal's ground, lists, text */
#define C_TERMFG pal[PAL_TERMFG]
#define C_ERR    pal[PAL_ERR]
#define C_SEL    pal[PAL_SEL]         /* selected text's background */
#define C_TAB    pal[PAL_TAB]         /* the focused window's tab: amber glass */
#define C_INK    pal[PAL_INK]         /* text on the accent (a tab, a chosen button) */
#define C_PANEL  pal[PAL_PANEL]       /* the ground of Settings, the editor's tree and tabs */
#define C_FIELD  pal[PAL_FIELD]       /* where you type */
#define C_GAP    pal[PAL_GAP]         /* the thin gap around a window */
#define C_ACCT   pal[PAL_ACCT]        /* the accent as text (titles, your words): readable on panels */
#define C_ISLB   C_LINE               /* (the name setup.c and panel.c use) */

#define K 2                           /* text scale of the desktop: 12 x 22 pixels a character */
#define KW (CW * K)
#define KH (CH * K)
/* The type scale, for dl_text (16.16): titles, the body (S(K)), small text
 * (hints, sizes, paths). At 100% each lands on a native font (draw.c):
 * 11 x 20, 9 x 16 and 8 x 15 screen pixels a character. */
#define ST 160200
#define SS 116510

void redraw(void);
void redraw_box(int x0, int y0, int x1, int y1);

/* ---- Windows of other programs (client.c, mk/atlas.h): ids W_CLIENT0 + 0..7 (after Install, 16). */
#define W_CLIENT0 17
void client_msg(long from, msg_t *m, const char *data, int uid);   /* ATLAS_WIN_...; uid: the user's (-1: none) */
int  client_used(int w);
void client_title(int w, char *t, size_t cap);
void client_info(int w, char *t, size_t cap);
void client_draw(int w, int x0, int y0, int x1, int y1, int focused);
void client_key(int w, int k);
int  client_raw(int w);                                /* 1: it takes the keys themselves (a game) */
void client_rawkey(int w, int k);
void client_focus(int w, int in);
int  client_pointer(int w, int over, int x, int y, int buttons, int wheel);  /* 1: it was over (or held from) its insides */
void client_closed(int w);                            /* the user closed it */
void client_logout(void);
void client_theme(void);                              /* the zoom changed: ATW_THEME to each */
void atlas_client_show(int w);                        /* (atlas.c) a new window in front; -1: redraw */
void atlas_client_gone(int w);                        /* (atlas.c) its program ended or closed it */
int  atlas_client_visible(int w);
void atlas_rebuild(void);                             /* (atlas.c) a window's pixels are elsewhere now */
int  atlas_dock(int w, int *x0, int *y0, int *x1, int *y1);   /* window w's row on the Deskbar (its app's, else the menu's) -> 1 */

/* ---- Click boxes: what a click at (x, y) means; searched from the last. */
enum { H_BTN = 1, H_WIN, H_STRIP, H_RES, H_MENU, H_PR, H_FIELD, H_LOGIN, H_ED,
       H_PANEL, H_PIN, H_PSEND, H_PSTOP, H_PSUG, H_PACT, H_PCLOSE, H_PMODE, H_SETUP,
       H_WTAB, H_WEDGE, H_WMBTN, H_SET, H_FILE, H_DBMENU, H_DBAPP, H_DBWS, H_DESK, H_PINS, H_REPO, H_MAIL, H_CAM, H_BTASK, H_INST, H_CLIENT };
void hitbox(int x0, int y0, int x1, int y1, int kind, int arg);
int  pill(int x, int y, const char *s, int on, int kind, int arg);   /* -> its right edge */
void label(int x, int y, const char *s, int k, uint32_t c);
static inline int tw(int n, int k) { return text_w(n, S(k)); }       /* n characters at scale k (mono) */
/* The proportional font (draw.h's SANS): titles, labels, buttons, names;
 * terminals, code and keys stay mono. label() and pill() use it up to
 * scale 3 (bigger text keeps the pixel font). */
#define SF(k) (S(k) | SANS)
#define STS   (ST | SANS)
#define SSS   (SS | SANS)
static inline int tws(const char *s, int k) { return text_sw(s, strlen(s), k > 3 ? S(k) : SF(k)); }   /* s at scale k, as label() draws it */
void say(const char *fmt, ...);
int  num(char *p, long v);
static inline const char *base_name(const char *p)   /* after the last '/' */
{ const char *b = p; for (; *p; p++) if (*p == '/') b = p + 1; return b; }

/* ---- The desktop (atlas.c), for the assistant's context and actions. */
int  atlas_may(const char *path, int write);           /* may the logged-in user read/write it? */
int  atlas_files(char *out, size_t cap);              /* "path\n"..., -> length */
int  atlas_open_file(const char *path);               /* in the editor: 0, or -ENOENT */
int  atlas_run_app(const char *path);                 /* a launcher (.app): 0, or -error */
int  atlas_find(const char *key, const char *value);  /* the files with that attribute, under the sia strip -> count */
extern int  atlas_debug;                              /* tests: log where things are drawn */
extern char clip[16384];                              /* the clipboard (copied text) */
extern int  clip_n;

/* ---- The login screen (atlas.c) and the first start on the screen (setup.c). */
long atlas_auth(msg_t *m);                            /* a request to the accounts server */
long atlas_wifi(msg_t *m);                            /* a request to the Wi-Fi server, -ENOENT if none */
void greeter_check(void);                             /* first start or not; tell auth */
void greeter_login(const char *name, const char *pw); /* log in (wipes nothing: the caller does) */
void setup_draw(void);
void setup_key(int c);
void setup_click(int kind, int arg);

/* ---- The assistant (panel.c): a window, talking to port "sia". */
void panel_init(long atlas_port);
void panel_ask(const char *question);                 /* asks (the desktop shows the window) */
void panel_draw(int x0, int y0, int x1, int y1, int focused);
int  panel_click(int kind, int arg);                  /* 1 if it was the panel's */
int  panel_key(int c);                                /* 1 if the panel took the key */
void panel_wheel(int w);
void panel_event(msg_t *m, const char *data);         /* a message from the panel's thread */
void panel_status(char *out, size_t cap);             /* "sia: local", "sia: idle"... */
const char *panel_last(int k);                        /* the k-th line from the end of the conversation, or 0 */
int  panel_unseen(void);                              /* an answer ended while its window did not have the keys */
void panel_frame(void);                               /* a new picture: its window not drawn yet */
#define ATLAS_SIA 101                                 /* message: panel thread -> atlas */

/* ---- The editor (edit.c): a window: the tree of files, the open files as tabs. */
int  edit_open(const char *path);                     /* in a tab (or its tab shown): 0 or -error */
int  edit_new(void);                                  /* an empty "untitled" tab (or that one shown): 0 or -error */
void edit_save_as(const char *path);                  /* the untitled tab's file (made, empty): saved there */
const char *edit_name(void);                          /* the tab shown's name ("untitled" before its first save) */
const char *edit_dir(void);                           /* the tree's folder: where an untitled file is saved */
int  edit_active(void);                               /* a file is open */
const char *edit_path(void);                          /* the file shown */
int  edit_dirty(void);                                /* ... has changes */
void edit_draw(int x0, int y0, int x1, int y1, int focused);
int  edit_key(int c);                                 /* 1 if taken; the last tab closed: no file open */
void edit_click(int arg, int x, int y);               /* (H_ED, arg) */
void edit_wheel(int arg, int w);
void edit_close(void);                                /* every tab, no question */
int  edit_close_window(void);                         /* the window's close: 0 if changes held it (asked) */
const char *atlas_home(void);                         /* the logged-in user's home folder ("" before) */
void atlas_save_as(void);                             /* the untitled tab: ask for a name (then edit_save_as) */

/* ---- Pins (pins.c): the GPIO pins as the tracks of a sequencer (docs/gpio.md). */
#define ATLAS_PINS 105                                /* message: its ticker -> atlas, ten times a second */
void pins_init(long atlas_port);
void pins_open(void);
void pins_close(void);
void pins_logout(void);
void pins_draw(int x0, int y0, int x1, int y1, int focused);
int  pins_click(int kind, int arg);
int  pins_key(int c);
void pins_wheel(int w);
int  pins_tick(void);                                 /* ATLAS_PINS: 1 if the window must be drawn again */

/* ---- Git (repo.c): a repository's changes, diffs, history; it runs /bin/git on console "atlas#REPO_CHAN". */
#define REPO_CHAN 9999
void repo_open(void);                                 /* (Files' folder, the last one, or one at home) */
void repo_close(void);
const char *repo_dir(void);
void repo_draw(int x0, int y0, int x1, int y1, int focused);
int  repo_click(int kind, int arg);
int  repo_key(int c);
void repo_wheel(int w);
int  repo_con(long from, msg_t *m, const char *data); /* 1 if it was git's console request */
int  repo_ended(long pid, int status);                /* 1 if it was git (the window: drawn again) */
void atlas_user(int *uid, int *gid, mk_groups_t *g);  /* (atlas.c) the logged-in user */

/* ---- Settings (settings.c): a window of the desktop: the screen's size,
 * the mouse, the assistant's model. */
extern acpi_status_t atlas_power;                     /* (atlas.c) battery, AC, lid from port "acpi"; flags 0: none */
extern int atlas_lid_sleep;                           /* the lid closed: sleep (1) or the screen off (0) */
#define ATLAS_REVERT 104                              /* message: a new screen size was not kept */
#define ATLAS_BT 106                                  /* message: Bluetooth's ticker (a scan or a pairing goes on) */
#define VPN_CHAN 9996                                 /* /bin/vpn (import, remove), run as root for the VPN page: console "atlas#VPN_CHAN" */
int  settings_vpn_con(long from, msg_t *m, const char *data);   /* CON_* from it -> 1 if it was its channel */
int  settings_bt_tick(void);                          /* ATLAS_BT: 1 if the window must be drawn again */
void settings_init(long atlas_port);
void settings_open(void);                             /* (shown: what is set now) */
void settings_close(void);
void settings_draw(int x0, int y0, int x1, int y1, int focused);
int  settings_click(int kind, int arg);               /* 1 if it was the window's */
int  settings_key(int c);                             /* 1 if taken (a field has the keys) */
void settings_wheel(int w);
void settings_revert(void);
/* (atlas.c) */
int  atlas_screen(int *w, int *h);                    /* the screen's size -> 1 if it can change */
int  atlas_set_size(int w, int h);                    /* 0, or -error (the size stays) */
void atlas_mouse(int speed, int swap, int reverse);   /* the user's mouse: applied and kept (~/.mouse) */
void atlas_mouse_get(int *speed, int *swap, int *reverse);
void atlas_zoom(int pct);                             /* the size of everything: 50..400 (%), the user's own (~/.look) */
void atlas_look(int m);                               /* the palette: 0 day, 1 night, 2 auto (by the clock), the user's own (~/.look) */
int  atlas_look_get(void);
int  atlas_zoom_get(void);
int  atlas_uid(void);                                 /* the logged-in user */

/* ---- Mail (mail.c): a window; /bin/mail -S, started as the user on the
 * console "atlas#MAIL_CHAN", does the talking to the servers. */
#define MAIL_CHAN 1000
void mail_open(void);
void mail_close(void);                                /* the window closed (or logout): the helper ends */
int  mail_on(void);
void mail_info(char *t, size_t cap);
void mail_draw(int x0, int y0, int x1, int y1, int focused);
int  mail_click(int kind, int arg);                   /* 1 if it was the window's */
int  mail_key(int c);                                 /* 1 if taken */
void mail_wheel(int arg, int w);
int  mail_console(long from, msg_t *m, const char *data);   /* CON_* from the helper -> 1: draw again */
int  mail_pick(const char *path);                     /* Files' double-click: 1 if Mail was picking a file to attach */
void mail_mailto(const char *url);                    /* a mailto: link: the window, writing to it */
void atlas_show(int w);                               /* (atlas.c) a window (WM_MAIL, WM_FILES) in front, opened if need be */
void mail_ended(int pid);                             /* a child of atlas ended */

/* ---- Camera (cam.c): the USB camera's picture, snapshots to ~/Pictures; a .ppm shown. */
#define ATLAS_CAM 107                                 /* message: its thread -> atlas, w[1] = 1: a new frame */
void cam_init(long atlas_port);
void cam_open(void);                                  /* the camera, live */
void cam_close(void);                                 /* the window closed: the camera too */
int  cam_show(const char *path);                      /* a .ppm instead: 0, or -error */
int  cam_tick(int frame);                             /* ATLAS_CAM -> 1: draw the picture again */
void cam_box(int *x0, int *y0, int *x1, int *y1);     /* where the picture was drawn */
void cam_info(char *t, size_t cap);
void cam_draw(int x0, int y0, int x1, int y1, int focused);
int  cam_click(int kind, int arg);

/* ---- Install (inst.c): SIEOS onto this PC's drive; it runs /bin/install as root on the console "atlas#INST_CHAN". */
#define INST_CHAN 9997
void inst_open(void);
void inst_close(void);
void inst_draw(int x0, int y0, int x1, int y1, int focused);
int  inst_click(int kind, int arg);
int  inst_key(int c);                                 /* 1 if taken */
int  inst_con(long from, msg_t *m, const char *data); /* 1 if it was the installer's console request */
int  inst_ended(long pid, int status);                /* 1 if it was the installer */
int  inst_offer(void);                                /* started from the USB key, a drive to install on */
void atlas_close(int w);                              /* (atlas.c) close a window */

/* ---- Files (files.c): a folder's contents, a window. */
void files_open(const char *dir);
void files_close(void);                               /* the window closed (or logout): its helpers end */
const char *files_dir(void);
int  files_console(long from, msg_t *m, const char *data);   /* CON_* from a helper (FILES_CHAN, + 1) -> 1: draw again */
void files_ended(int pid);                            /* a child of atlas ended */
void files_menu(int arg, int x, int y);               /* a right click on the window (its hit box arg) */
/* /bin/files -S as the user, on the consoles "atlas#FILES_CHAN" (listings) and FILES_CHAN + 1 (changes) */
#define FILES_CHAN 1001
/* (atlas.c) a menu of the window's own: fn(id) when an entry is chosen; label "": a separator */
void atlas_menu_begin(const char *title, void (*fn)(int id));
void atlas_menu_item(const char *label, int id);
void atlas_menu_show(int x, int y);
int  atlas_mods(void);                                /* the keys held: 1 Shift, 2 Ctrl */
void files_draw(int x0, int y0, int x1, int y1, int focused);
int  files_click(int kind, int arg);                  /* 1 if it was the window's */
int  files_key(int c);
void files_wheel(int w);

/* ---- Icons (icons.c): 12 x 12 pixel maps; the SIEOS cube, 16 x 16. */
enum { I_TERM, I_SIA, I_FOLDER, I_FILE, I_SETTINGS, I_APP, I_WINDOW, I_PINS, I_GIT, I_MAIL, I_CAM, I_N };
#define MAXAPP 32
const char *app_icon_line(int i);                    /* /etc/apps' i-th app's own icon (icon I_N + i; icons.c), or 0 */
int  app_icon(int i);                                 /* the app's icon: its own, or the one of what it opens */
int  app_icon_of(const char *prog);                  /* a program's name -> its app's icon (I_WINDOW: it has none) */
int  client_icon(int w);
void icon(int kind, int x, int y);
void logo(int x, int y, int scale);

/* ---- The windows (wm.c): a title tab as wide as the title (close, zoom),
 * moved by its tab, resized by its grip or edges; 4 workspaces. Window ids
 * are atlas's: 0..7 terminals, 8 the editor, 9 sia, 10 Settings, 11 Files, 12 Pins, 13 Git, 14 Mail, 15 Camera,
 * 16 Install. */
#define WM_MAX 25                                     /* (17..24: other programs' windows, client.c) */
#define WM_EDIT 8                                     /* (atlas's W_EDIT: opens bigger) */
#define WM_SIA 9
#define WM_SET 10
#define WM_FILES 11                                   /* (atlas's W_FILES: a list, opens smaller) */
#define WM_PINS 12                                    /* (atlas's W_PINS: opens bigger) */
#define WM_REPO 13                                    /* (atlas's W_REPO: opens bigger) */
#define WM_MAIL 14                                    /* (atlas's W_MAIL: opens bigger) */
#define WM_CAM 15
#define WM_INST 16
#define WM_NWS 4                                      /* workspaces */
#define TAB_H 34                                      /* a window's tab */
#define WM_STRIP 4                                    /* the glass over a window's insides: as at its sides (wm.c's RIM and 2) */
#define WM_BODY_DY (WM_STRIP - 48)                    /* wm_body's y0 from the window's top (insides: TBAR + 8 below it) */
#define ATLAS_ANIM 103                                /* message: the ghost's animation thread -> atlas */
void wm_init(long atlas_port);                        /* starts the animation's thread */
void wm_tick(void);                                   /* ATLAS_ANIM: the next frame of a window that comes or goes */
void wm_reset(void);                                  /* logout: no windows */
void wm_area(int x0, int y0, int x1, int y1);         /* where windows may go */
void wm_show(int w);                                  /* on the screen, in front (a new one is placed) */
void wm_min(int w);
void wm_toggle_max(int w);                            /* zoom: the whole desk, or back */
void wm_gone(int w);                                  /* closed */
int  wm_minimized(int w);
int  wm_box(int w, int *x0, int *y0, int *x1, int *y1);   /* 1: on the screen at that box */
int  wm_top(void);                                    /* the front window of this workspace, or -1 */
int  wm_workspace(void);                              /* 0..3 */
int  wm_ws_of(int w);
void wm_switch(int ws);
void wm_send(int w, int ws);
void wm_minimap(int ws, int x0, int y0, int x1, int y1, uint32_t c, uint32_t front);   /* its windows, small, in that box */
int  wm_grab(int kind, int arg, int x, int y);        /* a press on a tab or an edge: 1 if it starts a move */
void wm_motion(int x, int y);
void wm_drop(void);
int  wm_grabbed(void);                                /* the window being moved or resized */
void wm_ungrab(void);                                 /* the press was only a click */
void wm_draw(int focus, int keys);
/* (atlas.c) */
int  wm_state(int w);                                 /* 1 if window w exists */
void wm_title(int w, char *t, size_t cap);
int  wm_icon(int w);                                  /* its app's icon (I_...), on its tab */
void wm_info(int w, char *t, size_t cap);             /* its tab's small words ("80 x 25") */
void wm_body(int w, int x0, int y0, int x1, int y1, int keys);
