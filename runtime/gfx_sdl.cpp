// SDL2 + OpenGL ES 3 backend for Linux (RA3_LINUX).
//
// Same contract as gfx_gles.cpp: one GLES context, owned by one thread at a time; the platform thread starts as
// the owner (it draws the console / loading screen), the game (or its render thread) asks for ownership through
// acquire() and the platform thread hands it over in servicePlatform().
//
// The Vulkan renderer is Android-only; the functions d3d9_gl.cpp refers to are stubbed at the bottom so the
// GLES renderer compiles unchanged.
#ifdef RA3_LINUX
#include "gfx.h"

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <GLES3/gl3.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rt.h"
#include "vkb.h"
#include "vksh.h"
#include "d3d9_vk.h"

namespace gfx
{
namespace
{
std::mutex mu;
std::condition_variable cv;
SDL_Window* win = nullptr;
SDL_GLContext ctx = nullptr;
int surfW = 0, surfH = 0;
std::thread::id owner;
std::atomic<bool> ownerIsGame{false};
bool wantGame = false;
bool curValid = false;
std::atomic<int> ownerTid{0};
std::atomic<int64_t> lastDone{0};

int tid() { return (int)syscall(SYS_gettid); }
int64_t nowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void dropCurrent() { if (win && ctx) SDL_GL_MakeCurrent(win, nullptr); }

bool makeCurrentHere()
{
	if (!win || !ctx) return false;
	if (SDL_GL_MakeCurrent(win, ctx) != 0) { rt::log("gfx: SDL_GL_MakeCurrent failed: %s", SDL_GetError()); return false; }
	return true;
}
}   // namespace

void setWindow(void* w)
{
	std::lock_guard<std::mutex> l(mu);
	if (!w)
	{
		if (ctx)
		{
			if (owner == std::this_thread::get_id()) dropCurrent();
			SDL_GL_DeleteContext(ctx);
			ctx = nullptr;
		}
		win = nullptr; surfW = surfH = 0; owner = std::thread::id(); ownerIsGame = false; curValid = false; ownerTid = 0; wantGame = false;
		return;
	}
	win = (SDL_Window*)w;
	if (!ctx)
	{
		ctx = SDL_GL_CreateContext(win);
		if (!ctx) { rt::log("gfx: SDL_GL_CreateContext failed: %s", SDL_GetError()); win = nullptr; return; }
		SDL_GL_MakeCurrent(win, ctx);
		SDL_GL_SetSwapInterval(0);   // the game has its own limiter; do not wait for vblank in SwapWindow
	}
	SDL_GL_GetDrawableSize(win, &surfW, &surfH);
	owner = std::this_thread::get_id();
	ownerIsGame = false;
	curValid = true;
	ownerTid = 0;
	rt::log("gfx: SDL video=%s, GLES %s / %s, drawable %dx%d", SDL_GetCurrentVideoDriver(),
		(const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER), surfW, surfH);
}

void resize(int w, int h)
{
	std::lock_guard<std::mutex> l(mu);
	if (w > 0 && h > 0 && (w != surfW || h != surfH))
	{
		surfW = w; surfH = h;
		rt::log("gfx: drawable resized to %dx%d", surfW, surfH);
	}
}

bool ready()
{
	std::lock_guard<std::mutex> l(mu);
	return win && ctx && surfW > 0 && surfH > 0;
}

int width() { std::lock_guard<std::mutex> l(mu); return surfW; }
int height() { std::lock_guard<std::mutex> l(mu); return surfH; }
bool vulkan() { return false; }
bool ownedByGame() { return ownerIsGame.load(std::memory_order_relaxed); }

bool isOwner()
{
	return ownedByGame() && ownerTid.load(std::memory_order_relaxed) == tid();
}

bool acquire()
{
	std::unique_lock<std::mutex> l(mu);
	if (!win || !ctx) return false;
	if (ownerIsGame && owner == std::this_thread::get_id()) return true;
	wantGame = true;
	// the platform thread releases the context in servicePlatform()
	if (!cv.wait_for(l, std::chrono::seconds(3), [] { return !curValid || owner == std::thread::id(); }))
		rt::log("gfx: platform thread did not release the context");
	wantGame = false;
	owner = std::this_thread::get_id();
	ownerIsGame = true;
	ownerTid = tid();
	curValid = makeCurrentHere();
	if (!curValid) { ownerIsGame = false; owner = std::thread::id(); ownerTid = 0; }
	{ static int n = 0; if (n++ < 6) rt::log("gfx: game thread owns the context (%s) tid %d", curValid ? "ok" : "FAILED", tid()); }
	return curValid;
}

void release()
{
	std::unique_lock<std::mutex> l(mu);
	if (!ownerIsGame || owner != std::this_thread::get_id()) return;
	dropCurrent();
	curValid = false;
	owner = std::thread::id();
	ownerIsGame = false;
	ownerTid = 0;
	cv.notify_all();
}

void servicePlatform()
{
	std::unique_lock<std::mutex> l(mu);
	if (wantGame && !ownerIsGame && owner == std::this_thread::get_id())
	{
		dropCurrent();
		curValid = false;
		owner = std::thread::id();
		cv.notify_all();
	}
}

// No console overlay on Linux: logs go to stderr / the log file, the game draws its own loading screen.
void postOverlay(const uint32_t*, int, int) {}
void drawOverlayAndPresent() {}
void drawOverlay() { if (!ownerIsGame) return; }

void beginFrame() {}

void swap(int64_t)
{
	SDL_Window* w = nullptr;
	{ std::lock_guard<std::mutex> l(mu); w = win; }
	if (!ownerIsGame || !w) return;
	SDL_GL_SwapWindow(w);
}

// ---- frame pacing: the game's own limiter still runs; we only record the frame time (no delayed present yet)
void framePace()
{
	rt::limiterFrameDone();
	lastDone.store(nowNs(), std::memory_order_relaxed);
}
int64_t frameDone() { return lastDone.load(std::memory_order_relaxed); }
void noteSwap() {}
int64_t takePresentTime(uint64_t, int64_t) { return 0; }
void notePresented(uint64_t, int64_t, int64_t) {}
void noteAcquire(int64_t) {}
void noteRefresh(int64_t) {}
}   // namespace gfx

// ---- Vulkan renderer stubs (d3d9_gl.cpp still references these; the Vulkan backend is Android-only for now)
namespace vkb
{
bool wanted() { return false; }
bool setWindow(void*) { return false; }
bool ready() { return false; }
int width() { return 0; }
int height() { return 0; }
const char* failure() { return "Vulkan renderer is not built on Linux"; }
void postPicture(const uint32_t*, int, int) {}
void present(const Rect*, size_t, bool) {}
}

namespace vksh
{
void check(const std::vector<uint8_t>&) {}
}

namespace d3d
{
namespace vkr
{
bool init() { return false; }
void clear(uint32_t, uint32_t, uint32_t, uint32_t, float, uint32_t) {}
void draw(const DrawCall&) {}
void stretchRect(Obj*, const int32_t*, Obj*, const int32_t*, uint32_t) {}
bool present(int, int) { return false; }
int recordTid() { return -1; }
uint32_t drawsThisFrame() { return 0; }
void savePipeCacheIfNew() {}
void probeArm() {}
}
}
#endif   // RA3_LINUX
