// Linux host for RA3 Native: SDL2 window + GLES3 context, desktop input, game discovery and settings.
// Replaces android_main.cpp (NativeActivity, touch, storage permissions, on-screen console).
#include "game_build.h"

#include <SDL.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "gfx.h"
#include "hud.h"
#include "input.h"
#include "launch.h"
#include "rt.h"

namespace rt
{
extern bool gFps60;
}

namespace
{
std::string lower(std::string s)
{
	for (auto& c : s) c = (char)tolower((unsigned char)c);
	return s;
}

bool exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }

bool isDir(const std::string& p)
{
	struct stat st;
	return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void mkdirs(const std::string& p)
{
	std::string cur;
	for (size_t i = 0; i <= p.size(); i++)
	{
		if (i == p.size() || p[i] == '/')
		{
			if (!cur.empty() && !exists(cur)) mkdir(cur.c_str(), 0777);
		}
		if (i < p.size()) cur += p[i];
	}
}

std::string envOr(const char* name, const std::string& def)
{
	const char* v = getenv(name);
	return (v && *v) ? std::string(v) : def;
}

std::string exeDir()
{
	char buf[4096];
	ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
	if (n <= 0) return ".";
	buf[n] = 0;
	std::string s = buf;
	size_t k = s.rfind('/');
	return k == std::string::npos ? "." : s.substr(0, k);
}

// Looks for the game executable of this build inside dir or dir/Data (case-insensitive), like android_main's gameIn().
std::string gameIn(const std::string& dir)
{
	for (const std::string& base : {dir, dir + "/Data", dir + "/data", dir + "/DATA"})
	{
		DIR* d = opendir(base.c_str());
		if (!d) continue;
		while (auto* e = readdir(d))
		{
			if (lower(e->d_name) == gb::kExe) { std::string r = base + "/" + e->d_name; closedir(d); return r; }
		}
		closedir(d);
	}
	return "";
}

std::string defaultGameDir()
{
	if (const char* g = getenv("RA3_GAME")) if (*g) return g;
	const std::string home = envOr("HOME", ".");
	const std::string rel = "/steamapps/common/Command and Conquer Red Alert 3";
	for (const std::string& lib : {home + "/.local/share/Steam", home + "/.steam/steam", home + "/.var/app/com.valvesoftware.Steam/.local/share/Steam"})
	{
		std::string d = lib + rel;
		if (!gameIn(d).empty()) return d;
	}
	std::string local = exeDir() + "/game";   // a copy of the game folder beside the runner (as on the phone)
	if (!gameIn(local).empty()) return local;
	return "";
}

struct Options
{
	std::string game;
	std::string dataRoot;
	std::string configFile;
	std::string language = "english";
	std::string mod;
	std::string logFile;
	int width = 1280, height = 720;
	bool fullscreen = true;    // like the original PC game: fullscreen at the desktop resolution (override: --windowed)
	bool fps60 = false;
	bool cutscenes = false;   // intro/cutscene VP6 playback does not reach the screen yet; off by default (same as Android's default setup)
	bool haveWidth = false, haveHeight = false;
};

void loadConfigFile(const std::string& path, Options& o)
{
	std::ifstream f(path);
	if (!f) return;
	std::string ln;
	while (std::getline(f, ln))
	{
		if (!ln.empty() && ln.back() == '\r') ln.pop_back();
		if (ln.empty() || ln[0] == '#') continue;
		size_t eq = ln.find('=');
		if (eq == std::string::npos) continue;
		std::string k = ln.substr(0, eq), v = ln.substr(eq + 1);
		while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
		while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(0, 1);
		while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
		if (k == "game") o.game = v;
		else if (k == "data") o.dataRoot = v;
		else if (k == "language" && !v.empty()) o.language = v;
		else if (k == "mod") o.mod = v;
		else if (k == "log") o.logFile = v;
		else if (k == "cutscenes") o.cutscenes = v != "0" && v != "false";
		else if (k == "fps60") o.fps60 = v == "1" || v == "true";
		else if (k == "fullscreen") o.fullscreen = v == "1" || v == "true";
		else if (k == "width") { o.width = atoi(v.c_str()); o.haveWidth = true; }
		else if (k == "height") { o.height = atoi(v.c_str()); o.haveHeight = true; }
		else if (k == "size") { int w = 0, h = 0; if (sscanf(v.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0) { o.width = w; o.height = h; o.haveWidth = o.haveHeight = true; } }
	}
}

void usage(const char* argv0)
{
	fprintf(stderr,
		"usage: %s [options] [game-folder-or-ra3_1.13.game]\n"
		"  --game PATH        game folder (with Data/ra3_1.13.game) or the .game file\n"
		"  --data DIR         writable data folder (saves, options, logs; default ~/.local/share/ra3-native-linux)\n"
		"  --config FILE      config file (default ~/.config/ra3-native-linux/config.ini)\n"
		"  --language LANG    language of the SkuDef (default english; e.g. russian)\n"
		"  --mod NAME         mod .skudef in <game>/Mods to start\n"
		"  --windowed         run in a window (default: fullscreen at the desktop resolution)\n"
		"  --size WxH         windowed size (default 1280x720; use with --windowed)\n"
		"  --fullscreen       borderless fullscreen desktop (default)\n"
		"  --fps60            experimental 60 fps cap (same as ra3_fps60 on Android)\n"
		"  --cutscenes        play intro/cutscene movies (experimental: currently black)\n"
		"  --log FILE         log file (default <data>/logs/ra3_native.log)\n",
		argv0);
}

bool parseArgs(int argc, char** argv, Options& o)
{
	for (int i = 1; i < argc; i++)
	{
		std::string a = argv[i];
		auto need = [&](const char* what) -> const char* {
			if (i + 1 >= argc) { fprintf(stderr, "%s needs a value\n", what); return nullptr; }
			return argv[++i];
		};
		if (a == "--help" || a == "-h") { usage(argv[0]); return false; }
		else if (a == "--game") { const char* v = need("--game"); if (!v) return false; o.game = v; }
		else if (a == "--data") { const char* v = need("--data"); if (!v) return false; o.dataRoot = v; }
		else if (a == "--config") { const char* v = need("--config"); if (!v) return false; o.configFile = v; }
		else if (a == "--language") { const char* v = need("--language"); if (!v) return false; o.language = v; }
		else if (a == "--mod") { const char* v = need("--mod"); if (!v) return false; o.mod = v; }
		else if (a == "--log") { const char* v = need("--log"); if (!v) return false; o.logFile = v; }
		else if (a == "--size") { const char* v = need("--size"); if (!v) return false; int w = 0, h = 0; if (sscanf(v, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) { fprintf(stderr, "bad --size\n"); return false; } o.width = w; o.height = h; o.haveWidth = o.haveHeight = true; }
		else if (a == "--fullscreen") o.fullscreen = true;
		else if (a == "--windowed") o.fullscreen = false;
		else if (a == "--fps60") o.fps60 = true;
		else if (a == "--cutscenes") o.cutscenes = true;
		else if (a == "--no-cutscenes") o.cutscenes = false;
		else if (!a.empty() && a[0] == '-') { fprintf(stderr, "unknown option %s\n", a.c_str()); return false; }
		else if (o.game.empty()) o.game = a;
		else { fprintf(stderr, "unexpected argument %s\n", a.c_str()); return false; }
	}
	return true;
}

int mapButtons(Uint32 state)
{
	int b = 0;
	if (state & SDL_BUTTON_LMASK) b |= 1;    // left
	if (state & SDL_BUTTON_RMASK) b |= 2;    // right
	if (state & SDL_BUTTON_MMASK) b |= 4;    // middle
	return b;
}

int mouseButtonBit(Uint8 button)
{
	switch (button)
	{
	case SDL_BUTTON_LEFT: return 1;
	case SDL_BUTTON_RIGHT: return 2;
	case SDL_BUTTON_MIDDLE: return 4;
	default: return 0;
	}
}

// SDL physical key -> Android keycode, the language input.cpp already translates to Win32 VK / chars.
int androidKeyOf(SDL_Scancode sc)
{
	if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 29 + (sc - SDL_SCANCODE_A);   // AKEYCODE_A..Z
	if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return 8 + (sc - SDL_SCANCODE_1);     // AKEYCODE_1..9
	if (sc == SDL_SCANCODE_0) return 7;
	if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return 131 + (sc - SDL_SCANCODE_F1);
	if (sc >= SDL_SCANCODE_KP_0 && sc <= SDL_SCANCODE_KP_9) return 144 + (sc - SDL_SCANCODE_KP_0);
	switch (sc)
	{
	case SDL_SCANCODE_SPACE: return 62;
	case SDL_SCANCODE_RETURN: return 66;
	case SDL_SCANCODE_BACKSPACE: return 67;
	case SDL_SCANCODE_ESCAPE: return 111;
	case SDL_SCANCODE_TAB: return 61;
	case SDL_SCANCODE_UP: return 19;
	case SDL_SCANCODE_DOWN: return 20;
	case SDL_SCANCODE_LEFT: return 21;
	case SDL_SCANCODE_RIGHT: return 22;
	case SDL_SCANCODE_INSERT: return 124;
	case SDL_SCANCODE_HOME: return 122;
	case SDL_SCANCODE_END: return 123;
	case SDL_SCANCODE_PAGEUP: return 92;
	case SDL_SCANCODE_PAGEDOWN: return 93;
	case SDL_SCANCODE_LSHIFT: return 59;
	case SDL_SCANCODE_RSHIFT: return 60;
	case SDL_SCANCODE_LCTRL: return 113;
	case SDL_SCANCODE_RCTRL: return 114;
	case SDL_SCANCODE_LALT: return 57;
	case SDL_SCANCODE_RALT: return 58;
	case SDL_SCANCODE_MINUS: return 69;
	case SDL_SCANCODE_EQUALS: return 70;
	case SDL_SCANCODE_COMMA: return 55;
	case SDL_SCANCODE_PERIOD: return 56;
	case SDL_SCANCODE_SLASH: return 76;
	case SDL_SCANCODE_SEMICOLON: return 74;
	case SDL_SCANCODE_APOSTROPHE: return 75;
	case SDL_SCANCODE_LEFTBRACKET: return 71;
	case SDL_SCANCODE_RIGHTBRACKET: return 72;
	case SDL_SCANCODE_BACKSLASH: return 73;
	case SDL_SCANCODE_GRAVE: return 68;
	case SDL_SCANCODE_CAPSLOCK: return 115;
	case SDL_SCANCODE_PAUSE: return 121;
	case SDL_SCANCODE_SCROLLLOCK: return 116;
	case SDL_SCANCODE_NUMLOCKCLEAR: return 143;
	case SDL_SCANCODE_KP_DIVIDE: return 154;
	case SDL_SCANCODE_KP_MULTIPLY: return 155;
	case SDL_SCANCODE_KP_MINUS: return 156;
	case SDL_SCANCODE_KP_PLUS: return 157;
	case SDL_SCANCODE_KP_PERIOD: return 158;
	case SDL_SCANCODE_KP_ENTER: return 160;
	default: return 0;
	}
}

bool gWindowClosed = false;

// The game creates a fresh profile with Resolution = 800 600 (4:3). The Linux host runs fullscreen at the
// desktop resolution by default (like the original PC game); on the first start of a profile set its Resolution
// once to that native desktop size so the picture is 1:1 with the screen and never upscaled from a small back buffer.
// Marker format: "v2 W H". Old markers from the previous host version (two bare numbers) are migrated once.
// Explicit resolutions copied from a Windows profile (not 800x600, no old marker) are kept; after the v2 marker
// is written, changes made in the game's own Options are never touched.
void migrateProfileResolution(const std::string& dataRoot, int w, int h)
{
	if (w < 640 || h < 360) return;
	const std::string root = dataRoot + "/users/player/documents/red alert 3/profiles";
	DIR* d = opendir(root.c_str());
	if (!d) return;
	while (auto* e = readdir(d))
	{
		if (e->d_name[0] == '.') continue;
		const std::string dir = root + "/" + e->d_name;
		const std::string opt = dir + "/Options.ini";
		const std::string marker = dir + "/.ra3linux_display";
		if (!isDir(dir) || !exists(opt)) continue;
		bool v2 = false, oldMarker = false;
		if (exists(marker))
		{
			std::string mtext;
			std::ifstream mf(marker, std::ios::binary);
			std::getline(mf, mtext);
			if (!mtext.empty() && mtext.back() == '\r') mtext.pop_back();
			v2 = mtext.rfind("v2 ", 0) == 0;
			oldMarker = !v2;
		}
		if (v2) continue;
		std::ifstream in(opt, std::ios::binary);
		if (!in) continue;
		std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		in.close();
		std::string out;
		size_t pos = 0;
		int curW = 0, curH = 0;
		bool changed = false;
		while (pos < text.size())
		{
			size_t eol = text.find('\n', pos);
			std::string full = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
			pos = eol == std::string::npos ? text.size() : eol + 1;
			bool cr = !full.empty() && full.back() == '\r';
			std::string line = cr ? full.substr(0, full.size() - 1) : full;
			char key[64] = {};
			int rw = 0, rh = 0;
			if (sscanf(line.c_str(), " %63[A-Za-z] = %d %d", key, &rw, &rh) == 3 && lower(key) == "resolution" && rw > 0 && rh > 0)
			{
				curW = rw; curH = rh;
				bool autoSet = oldMarker || (rw == 800 && rh == 600);
				if (autoSet && (rw != w || rh != h))
				{
					line = "Resolution = " + std::to_string(w) + " " + std::to_string(h);
					changed = true;
				}
			}
			out += line;
			if (cr) out += '\r';
			if (eol != std::string::npos) out += '\n';
		}
		if (curW == 0) continue;
		if (changed)
		{
			std::ofstream o(opt, std::ios::binary | std::ios::trunc);
			if (o) o.write(out.data(), (std::streamsize)out.size());
			rt::log("display: profile %s: Resolution %d %d -> %d %d (native desktop)", e->d_name, curW, curH, w, h);
		}
		else rt::log("display: profile %s: keeping Resolution %d %d (native desktop %dx%d)", e->d_name, curW, curH, w, h);
		std::ofstream m(marker, std::ios::binary | std::ios::trunc);
		if (m) m << "v2 " << w << " " << h << "\n";
	}
	closedir(d);
}

void updateSizes(SDL_Window* win)
{
	int dw = 0, dh = 0, ww = 0, wh = 0;
	SDL_GL_GetDrawableSize(win, &dw, &dh);
	SDL_GetWindowSize(win, &ww, &wh);
	if (dw <= 0 || dh <= 0) return;
	gfx::resize(dw, dh);
	input::setEventSpace(ww, wh);
	input::setScreen(dw, dh);
}

void toggleFullscreen(SDL_Window* win)
{
	bool fs = (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) != 0;
	SDL_SetWindowFullscreen(win, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
	rt::log("display: fullscreen %s", fs ? "off" : "on (desktop)");
}

void handleEvent(SDL_Window* win, SDL_Event& ev)
{
	switch (ev.type)
	{
	case SDL_QUIT:
		gWindowClosed = true;
		break;
	case SDL_WINDOWEVENT:
		if (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED || ev.window.event == SDL_WINDOWEVENT_RESIZED || ev.window.event == SDL_WINDOWEVENT_MOVED)
			updateSizes(win);
		break;
	case SDL_MOUSEMOTION:
		input::onMouse(2 /* MOVE */, (float)ev.motion.x, (float)ev.motion.y, mapButtons(ev.motion.state), 0.f);
		break;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
	{
		int bit = mouseButtonBit(ev.button.button);
		if (!bit) break;
		Uint32 st = SDL_GetMouseState(nullptr, nullptr);
		int buttons = mapButtons(st);
		if (ev.type == SDL_MOUSEBUTTONDOWN) buttons |= bit;
		else buttons &= ~bit;
		input::onMouse(ev.type == SDL_MOUSEBUTTONDOWN ? 0 /* DOWN */ : 1 /* UP */, (float)ev.button.x, (float)ev.button.y, buttons, 0.f);
		break;
	}
	case SDL_MOUSEWHEEL:
	{
		int x = 0, y = 0;
		SDL_GetMouseState(&x, &y);
		if (ev.wheel.y != 0) input::onMouse(2 /* MOVE */, (float)x, (float)y, mapButtons(SDL_GetMouseState(nullptr, nullptr)), (float)ev.wheel.y);
		break;
	}
	case SDL_KEYDOWN:
	case SDL_KEYUP:
	{
		// F11 / Alt+Enter: fullscreen toggle (the desktop original fullscreen is borderless at the desktop size)
		if (ev.key.keysym.sym == SDLK_F11 || (ev.key.keysym.sym == SDLK_RETURN && (ev.key.keysym.mod & KMOD_ALT)))
		{
			if (ev.type == SDL_KEYDOWN && ev.key.repeat == 0) toggleFullscreen(win);
			break;
		}
		int k = androidKeyOf(ev.key.keysym.scancode);
		if (!k) break;
		bool down = ev.type == SDL_KEYDOWN;
		int meta = (ev.key.keysym.mod & KMOD_SHIFT) ? 0x1 : 0;   // META_SHIFT_ON
		input::onKey(down, k, meta);
		break;
	}
	default:
		break;
	}
}
}   // namespace

int main(int argc, char** argv)
{
	Options o;
	const std::string home = envOr("HOME", ".");
	const std::string dataBase = envOr("XDG_DATA_HOME", home + "/.local/share");
	const std::string confBase = envOr("XDG_CONFIG_HOME", home + "/.config");
	// The config file is read first, then the command line overrides it (a first pass finds --config).
	std::string cfg = confBase + "/ra3-native-linux/config.ini";
	for (int i = 1; i < argc; i++)
		if (std::string(argv[i]) == "--config" && i + 1 < argc) cfg = argv[i + 1];
	o.configFile = cfg;
	loadConfigFile(cfg, o);
	if (!parseArgs(argc, argv, o)) return 2;
	if (o.dataRoot.empty()) o.dataRoot = dataBase + "/ra3-native-linux";
	mkdirs(o.dataRoot);
	mkdirs(o.dataRoot + "/logs");
	mkdirs(o.dataRoot + "/mods");
	mkdirs(o.dataRoot + "/maps");
	if (o.logFile.empty()) o.logFile = o.dataRoot + "/logs/ra3_native.log";

	std::string gameFile, gameRoot;
	std::string gdir = o.game.empty() ? defaultGameDir() : o.game;
	if (gdir.empty())
	{
		fprintf(stderr, "RA3 Native Linux: game not found. Pass --game <folder with Data/%s> or set RA3_GAME.\n", gb::kExe);
		return 2;
	}
	if (isDir(gdir))
	{
		gameFile = gameIn(gdir);
		if (gameFile.empty()) { fprintf(stderr, "RA3 Native Linux: %s not found in %s (or its Data folder)\n", gb::kExe, gdir.c_str()); return 2; }
	}
	else if (exists(gdir))
	{
		gameFile = gdir;
	}
	else { fprintf(stderr, "RA3 Native Linux: game path %s does not exist\n", gdir.c_str()); return 2; }
	{
		std::string dir = gameFile.substr(0, gameFile.rfind('/'));
		std::string leaf = lower(dir.substr(dir.rfind('/') == std::string::npos ? 0 : dir.rfind('/') + 1));
		gameRoot = leaf == "data" ? dir.substr(0, dir.rfind('/')) : dir;
	}

	rt::config.gameRoot = gameRoot;
	rt::config.dataRoot = o.dataRoot;
	rt::config.logFile = o.logFile;
	rt::config.language = o.language;
	rt::config.mod = o.mod;
	rt::config.playMovies = o.cutscenes;
	rt::config.fps60 = o.fps60;
	rt::config.renderer = "opengl";
	rt::config.rendererSet = true;
	rt::config.framePacing = false;   // no compositor timestamps here; the game's own limiter paces frames
	rt::config.upscaler = 0;          // plain blit by default: original picture quality (SGSR/FSR are opt-in modern options)
	rt::config.fastShaders = false;   // full highp shaders, like the PC game
	rt::config.fxaa = false;
	rt::config.renderScale = 0;       // render at the display resolution
	rt::config.wideScreen = false;
	rt::gFps60 = o.fps60;

	rt::log("RA3 Native Linux: game file %s", gameFile.c_str());
	rt::log("RA3 Native Linux: game root %s", gameRoot.c_str());
	rt::log("RA3 Native Linux: data root %s, log %s", o.dataRoot.c_str(), o.logFile.c_str());

	SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
	SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");   // the first click into an unfocused window must reach the game
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0)
	{
		rt::log("SDL_Init failed: %s", SDL_GetError());
		return 1;
	}
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_EGL, 1);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
	SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
	Uint32 wflags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
	if (o.fullscreen) wflags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
	std::string title = std::string("Red Alert 3 - ") + gb::kVer + " (RA3 Native Linux)";
	SDL_Window* win = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, o.width, o.height, wflags);
	if (!win) { rt::log("SDL_CreateWindow failed: %s", SDL_GetError()); return 1; }
	SDL_RaiseWindow(win);
	SDL_SetWindowInputFocus(win);   // X11/Wayland without a window manager: the first click should not be eaten by focus
	gfx::setWindow(win);
	// Let the compositor settle the window (a kiosk shell may resize it to the screen right after mapping; a normal
	// desktop keeps the requested size) before choosing the game's resolution.
	updateSizes(win);
	for (int i = 0; i < 25; i++)
	{
		SDL_Event ev;
		while (SDL_PollEvent(&ev)) handleEvent(win, ev);
		SDL_Delay(10);
	}
	int dw = 0, dh = 0, ww = 0, wh = 0;
	SDL_GL_GetDrawableSize(win, &dw, &dh);
	SDL_GetWindowSize(win, &ww, &wh);
	rt::log("window: %dx%d (drawable %dx%d), video driver %s", ww, wh, dw, dh, SDL_GetCurrentVideoDriver());
	// The game should render at the desktop's native resolution (1:1 in fullscreen, downscaled in a window).
	int targetW = dw, targetH = dh;
	SDL_DisplayMode dm{};
	int disp = SDL_GetWindowDisplayIndex(win);
	if (disp >= 0 && SDL_GetDesktopDisplayMode(disp, &dm) == 0 && dm.w > 0 && dm.h > 0) { targetW = dm.w; targetH = dm.h; }
	rt::log("display: desktop %dx%d, drawable %dx%d", targetW, targetH, dw, dh);
	updateSizes(win);
	migrateProfileResolution(o.dataRoot, targetW, targetH);

	input::setOption("touch_mode", "0");
	input::setOption("hide_buttons", "1");
	input::setOption("button_haptics", "0");
	hud::setHidden(true);   // no touch hotkey buttons on the desktop at all
	input::logOptions();
	// One cursor only: the game's own cursor is drawn by the runtime (the original .ani/.cur assets); hide the
	// desktop's hardware cursor and seed the game cursor position from the real pointer.
	SDL_ShowCursor(SDL_DISABLE);
	{
		int mx = 0, my = 0;
		Uint32 mstate = SDL_GetMouseState(&mx, &my);
		input::onMouse(2 /* MOVE */, (float)mx, (float)my, mapButtons(mstate), 0.f);
	}

	rt::spawnHostThread([gameFile] {
		int code = rt::launch(gameFile);
		rt::log("game exited with code %d", code);
		fflush(stderr);
		_exit(code);
	}, 256u << 20);

	while (!gWindowClosed)
	{
		SDL_Event ev;
		while (SDL_PollEvent(&ev)) handleEvent(win, ev);
		gfx::servicePlatform();
		SDL_Delay(1);
	}
	rt::log("window closed: exiting");
	fflush(stderr);
	_exit(0);
}
