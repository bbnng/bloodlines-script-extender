# Drawing with Direct3D 9

b0.5.49 (appended to `BLSE_HostAPI`; check `BLSE_HOST_HAS(host, add_device_callback)` before use).

The [HUD overlay](interface.md#hud-overlay) draws text, boxes, images and shapes. For anything else, such as a blurred background behind a menu, glow, heat haze or 3D shapes, a native plugin can draw with the game's own Direct3D 9 device, at a point BLSE chooses: just before BLSE's overlay paints its elements, or just after. A weapon wheel then draws a blurred copy of the screen before the overlay, and its wheel (made of `hud_*` elements) stays sharp on top.

Python has no access to this: Direct3D is for native code.

## The functions

```c
int   add_draw_callback(void *context, int when, BLSE_DrawFn callback, void *user);
int   remove_draw_callback(void *context, int when, BLSE_DrawFn callback, void *user);
void *d3d9_device(void *context);                       /* IDirect3DDevice9*, or NULL */
int   add_device_callback(void *context, BLSE_DeviceEventFn callback, void *user);

typedef void (BLSE_CALL *BLSE_DrawFn)(const BLSE_DrawFrame *frame, void *user);
typedef void (BLSE_CALL *BLSE_DeviceEventFn)(int event, void *device, void *user);
```

`when` is `BLSE_DRAW_BEFORE_OVERLAY` (after everything the game draws: the 3D view, its HUD, its menus and windows, mod panels; BLSE's overlay comes next) or `BLSE_DRAW_AFTER_OVERLAY` (after the overlay and the cursor-mode pointer: on top of everything). A callback (the same function and `user`) is added once per `when`; callbacks run in the order they were added. All four functions are for the main thread; they return 1, or 0 (`add_*`: an invalid `when`, a NULL callback, already added; `remove_draw_callback`: not added).

Nothing is installed until a plugin calls one of them. The draw callbacks run inside BLSE's existing overlay paint hook; device events come from the game's own release/restore step (no hook).

### BLSE_DrawFrame

| Field | Meaning |
|---|---|
| `struct_size` | `sizeof(BLSE_DrawFrame)` when called |
| `when` | which of the two calls this is |
| `width`, `height` | the screen in pixels |
| `flags` | `BLSE_DRAW_LEVEL` a level runs; `BLSE_DRAW_HUD` BLSE's overlay shows over play (a level runs and no game screen covers it; the console does not count); `BLSE_DRAW_MENU` a game screen other than the console, or the game menu, is up; `BLSE_DRAW_CONSOLE` the console is open; `BLSE_DRAW_LOADING` the loading screen is up (also while it fades out) |
| `overlay_alpha` | 0..255: how much of the game's HUD and the overlay shows: 255 in play, rising while the loading screen fades out, 0 when hidden. Fade your drawing with it to match the HUD |
| `device` | the `IDirect3DDevice9*`, or NULL (see below) |
| `frame` | counts painted frames; both calls of one frame carry the same number |

## When callbacks are called

On every frame the game paints its interface, which is every rendered frame:

- while a level runs (play, with or without the HUD);
- with game screens and the game menu open, in the main menu (no level), with the console open;
- for the frames the engine paints while a level loads (the loading screen; there are few);
- not for frames the game does not paint (the window minimized), not while the device is lost (callbacks run, but with `device` NULL), and not at all if BLSE's HUD overlay is unavailable (another `vguimatsurface.dll` than the analyzed one; the log says "HUD overlay unavailable").

Decide from `flags` whether to draw: a weapon wheel draws while `BLSE_DRAW_HUD` is set (or only while it is open), an effect for menus while `BLSE_DRAW_MENU` is set.

## The device and what BLSE does around your callback

`frame->device` (and `d3d9_device`) is the game's device, without an added reference (do not `Release` it). It is NULL when the game's `shaderapidx9.dll` or `MaterialSystem.dll` is not the analyzed version (BLSE could not pass device loss on, so it does not hand the device out), before the game created it, between `BLSE_DEVICE_LOST` and `BLSE_DEVICE_RESET`, and when BLSE could not save the device state (logged once).

At that point the game's frame is being built: the scene is open (the game's `BeginScene` came before, its `EndScene` and `Present` come after), and render target 0 is the frame (normally the back buffer). Drawing lands on screen; `StretchRect` from render target 0 copies what is on screen so far.

Before each callback BLSE

1. flushes the game's buffered drawing (the game batches interface quads: without this, quads drawn just before would land on top of yours, and a copy of the screen would miss them);
2. saves the device state: a `D3DSBT_ALL` state block (render, sampler and texture stage states, textures, shaders and their constants, vertex streams, index buffer, vertex declaration and FVF, viewport, scissor rectangle, transforms, clip planes, lights, material), render targets 0..3 and the depth-stencil surface.

After the callback it sets the render targets and depth-stencil surface back and applies the state block. So:

- **Set every state you rely on.** The game leaves the device in whatever state its last draw needed: z test, alpha test and blending, cull mode, scissor test, fog, clip planes, sRGB writes, shaders, texture stages, sampler filtering and addressing. The test plugin's `set_states` lists the usual ones for 2D drawing with pre-transformed vertices.
- **Change nothing outside that state**: do not release game objects or the device, do not call `BeginScene`, `EndScene`, `Present`, `Reset`, `SetGammaRamp`, `SetDialogBoxMode`, `SetCursorProperties`, `SetSoftwareVertexProcessing`, `EvictManagedResources`.
- Unbind your own textures before returning if you want them freed promptly (the restore puts the game's back anyway).
- Keep it short: it runs every frame, inside the game's paint.
- **Add the callback only while you draw.** BLSE flushes the game's drawing and saves and restores the whole device state around every call, also when your callback returns at once: that costs every frame. While there is nothing to draw (the wheel is closed), remove it, and add it again when needed (from a message or key handler, on the main thread; a callback may remove itself).
- Use only standard Direct3D 9 (no `d3dx9`, which may not be installed; compile shaders offline or ship bytecode). DXVK and overlays such as ReShade then work too.

Draw before the overlay to put something under BLSE's elements, after it to cover them. The game's own HUD and menus are always under both.

## Device loss and reset

`add_device_callback`: `BLSE_DEVICE_LOST` comes before the game resets the device (Alt+Tab from full screen, a resolution or display mode change in the options): release, at once, every `D3DPOOL_DEFAULT` resource you made (render targets, dynamic buffers, textures in the default pool), state blocks, queries and additional swap chains, or the game's `Reset` fails. `BLSE_DEVICE_RESET` comes after the reset worked: make them again, or lazily the next time you draw. `D3DPOOL_MANAGED` resources survive a reset. `device` is the device. Called on the main thread; a crash disables the plugin.

A plugin that makes default-pool resources must add a device callback.

## Crashes and unloading

Each callback runs under BLSE's crash guard: a crash inside it disables the plugin (its callbacks are removed with everything else) and is logged; BLSE then restores the device state as usual. Callbacks also go when a plugin declines to load. A callback may remove itself or another one; a removed callback is not called again, also later in the same frame.

## Example: a blurred box behind a wheel

The outline:

```c
#include <d3d9.h>
static void BLSE_CALL draw(const BLSE_DrawFrame* f, void* user) {
    /* added when the wheel opens, removed when it closes (see above) */
    if (!(f->flags & BLSE_DRAW_HUD) || !f->device) return;
    IDirect3DDevice9* d = (IDirect3DDevice9*)f->device;
    IDirect3DSurface9* screen = NULL;
    if (FAILED(d->GetRenderTarget(0, &screen))) return;
    /* 1. StretchRect(screen, &rect, copy, NULL, D3DTEXF_NONE): the region, same size.
       2. Halve it a few times by drawing textured quads into smaller render-target textures
          (bilinear filtering averages 2x2 texels), blur the smallest one (a few bilinear taps
          at growing offsets), draw it back up level by level.
       3. SetRenderTarget(0, screen) and draw the result over the region, darkened a little. */
    screen->Release();
}
static void BLSE_CALL device_event(int event, void* device, void* user) {
    if (event == BLSE_DEVICE_LOST) release_render_targets();
}
/* in BLSE_PluginLoad: */
host->add_device_callback(host->context, device_event, NULL);
/* when the wheel opens / closes (main thread): */
host->add_draw_callback(host->context, BLSE_DRAW_BEFORE_OVERLAY, draw, NULL);
host->remove_draw_callback(host->context, BLSE_DRAW_BEFORE_OVERLAY, draw, NULL);
```

The wheel itself is ordinary `hud_*` elements (in Python or from the plugin), drawn by the overlay after the blur.

## How it works

The device comes from `shaderapidx9.dll` (its `CShaderAPIDX8`, the `ShaderApi027` interface, keeps it at +0x1C). Device loss: the material system calls its list of release functions before every `Reset` and its restore functions after; BLSE adds one of each. The game creates a pure device on most hardware (`D3DCREATE_PUREDEVICE`): BLSE logs the creation flags once.
