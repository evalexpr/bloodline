#include <SDL2/SDL.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../canvas.c"

static int32_t payload[4];

static void send_event(SDL_Event event, int kind) {
    assert(SDL_PushEvent(&event) == 1);
    int got;
    do {
        got = bl_poll(payload, 4);
    } while (got && got != kind);
    assert(got == kind);
}

static void press(SDL_Keycode key, Uint16 mod, int code) {
    SDL_Event e = { .type = SDL_KEYDOWN };
    e.key.keysym.sym = key;
    e.key.keysym.mod = mod;
    send_event(e, 2);
    assert(payload[0] == code);
}

int main(void) {
    const void *empty = "";
    assert(bl_open(400, 300, 2 | 8 | 16, 0, (const void *)"20x35", 5,
                   (const void *)"Orbit", 5, empty, 0, empty, 0, 25));
    SDL_Window *window = C.window;
    assert(window);
    Uint32 flags = SDL_GetWindowFlags(window);
    assert(flags & SDL_WINDOW_BORDERLESS);
    assert(!(flags & SDL_WINDOW_RESIZABLE));
    assert(!(flags & SDL_WINDOW_FULLSCREEN));
    int x, y;
    SDL_GetWindowPosition(window, &x, &y);
    assert(x == 20 && y == 35);
    bl_begin(0x112233, 1.0);
    bl_dot(200, 150, 30, 0xff4499, 1.0);
    assert(bl_present());
    press(SDLK_k, 0, 'k');
    press(SDLK_SPACE, 0, 32);
    press(SDLK_TAB, 0, 9);
    press(SDLK_ESCAPE, 0, 27);
    press(SDLK_KP_PLUS, 0, 1003);
    press(SDLK_KP_MINUS, 0, 1004);
    press(SDLK_F12, 0, 1001);
    assert(bl_shot());
    press(SDLK_RETURN, KMOD_ALT, 1002);
    bl_fullscreen();
    assert(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN);
    bl_fullscreen();
    assert(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
    bl_cursor(0);
    assert(SDL_ShowCursor(SDL_QUERY) == SDL_DISABLE);
    bl_cursor(1);
    assert(SDL_ShowCursor(SDL_QUERY) == SDL_ENABLE);
    SDL_Event mouse = { .type = SDL_MOUSEBUTTONDOWN };
    mouse.button.button = SDL_BUTTON_RIGHT;
    mouse.button.x = 70;
    mouse.button.y = 81;
    send_event(mouse, 4);
    assert(payload[0] == 70 && payload[1] == 81 && payload[2] == 3);
    SDL_Event wheel = { .type = SDL_MOUSEWHEEL };
    wheel.wheel.y = -1;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    wheel.wheel.preciseY = -1;
#endif
    send_event(wheel, 6);
    assert(payload[0] == -1);
    send_event((SDL_Event){ .type = SDL_QUIT }, 1);
    assert(bl_close());
    puts("SDL window, input and screenshot checks passed");
}
