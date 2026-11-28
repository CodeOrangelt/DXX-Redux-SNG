/*
THE COMPUTER CODE CONTAINED HEREIN IS THE SOLE PROPERTY OF PARALLAX
SOFTWARE CORPORATION ("PARALLAX").  PARALLAX, IN DISTRIBUTING THE CODE TO
END-USERS, AND SUBJECT TO ALL OF THE TERMS AND CONDITIONS HEREIN, GRANTS A
ROYALTY-FREE, PERPETUAL LICENSE TO SUCH END-USERS FOR USE BY SUCH END-USERS
IN USING, DISPLAYING,  AND CREATING DERIVATIVE WORKS THEREOF, SO LONG AS
SUCH USE, DISPLAY OR CREATION IS FOR NON-COMMERCIAL, ROYALTY OR REVENUE
FREE PURPOSES.  IN NO EVENT SHALL THE END-USER USE THE COMPUTER CODE
CONTAINED HEREIN FOR REVENUE-BEARING PURPOSES.  THE END-USER UNDERSTANDS
AND AGREES TO THE TERMS HEREIN AND ACCEPTS THE SAME BY USE OF THIS FILE.
COPYRIGHT 1993-1999 PARALLAX SOFTWARE CORPORATION.  ALL RIGHTS RESERVED.
*/

/*
 *
 * prototype definitions for descent.cfg reading/writing
 *
 */


#ifndef _CONFIG_H
#define _CONFIG_H

#define MENU_BACKGROUND_LEN 64
// SNG: the art shown until the player picks another. D1's default points at
// its hi-res add-on's jup01h.pcx; D2 has no equivalent add-on, so this stays
// empty and nk_ui_draw_backdrop() falls back to the stock menu background.
#define MENU_BACKGROUND_DEFAULT "pcx:mars01h.pcx"

#include "player.h"
#include "mission.h"

typedef struct Cfg
{
	ubyte DigiVolume;
	ubyte MusicVolume;
	int ReverseStereo;
	int OrigTrackOrder;
	int MusicType;
	int CMLevelMusicPlayOrder;
	int CMLevelMusicTrack[2];
	char CMLevelMusicPath[PATH_MAX+1];
	char CMMiscMusic[5][PATH_MAX+1];
	int GammaLevel;
	char LastPlayer[CALLSIGN_LEN+1];
	char LastMission[MISSION_NAME_LEN+1];
	int ResolutionX;
	int ResolutionY;
	int AspectX;
	int AspectY;
	int WindowMode;
	int TexFilt;
	int MovieTexFilt;
	int MovieSubtitles;
	int VSync;
	int Multisample;
	int FPSIndicator;
	int AutoDownloadMissions;
	int MouseDebugIndicator;
	int FOVZoom;
	int Grabinput;
	int ClassicDepth;
	int BorderlessWindow;
	int Display;	// SNG: monitor index, read once at video init
	int MenuColor;	// SNG: accent colour family of the menus, see nk_ui.c
	int UiScale;	// SNG: menu size in percent, see nk_ui_scale()
	int UiTextScale;	// SNG: text size relative to UiScale, percent
	int UiRowSpacing;	// SNG: gap between rows, percent of stock
	int UiPanelWidth;	// SNG: menu panel width, percent of stock
	int UiWideLayout;	// SNG: how far menus may spread on ultrawides, percent of a 16:9 slice
	int UiFitMenus;	// SNG: shrink a menu taller than the screen instead of scrolling
	int UiTabs;	// SNG: menu sections as tabs across the top instead of fold-outs
	int PadPause;	// SNG: pad button that opens the game menu (Esc), -1 none; not per pilot
	char MenuBackground[MENU_BACKGROUND_LEN];	// SNG: screenshot file in SCRNS_DIR, empty = stock
} __pack__ Cfg;

extern struct Cfg GameCfg;
#define PAD_PAUSE_DEFAULT 7	// Start on an Xbox-style pad

//#ifdef USE_SDLMIXER
//#define EXT_MUSIC_ON (GameCfg.SndEnableRedbook || GameCfg.JukeboxOn)
//#else
//#define EXT_MUSIC_ON (GameCfg.SndEnableRedbook)		// JukeboxOn shouldn't do anything if it's not supported
//#endif

extern int ReadConfigFile(void);
extern int WriteConfigFile(void);

#endif
