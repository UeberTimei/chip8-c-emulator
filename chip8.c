#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "SDL.h"

// SDL Container object
typedef struct {
  SDL_Window *window;
  SDL_Renderer *renderer;
} sdl_t;

// Emulator configuration object
typedef struct {
  uint32_t window_width;
  uint32_t window_height;
  uint32_t foreground_color;
  uint32_t background_color;
  uint32_t scale_factor;
} config_t;

// Emulator states
typedef enum {
  QUIT,
  RUNNING,
  PAUSED,
} emulator_state_t;

// CHIP8 Machine object
typedef struct {
  emulator_state_t state;
} chip8_t;

bool init_sdl(sdl_t *sdl, const config_t config) {
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
    SDL_Log("Could not initialize SDL subsystems! %s\n", SDL_GetError());
    return false;
  }

  sdl->window = SDL_CreateWindow("UeberCHIP-8 Emulator", SDL_WINDOWPOS_CENTERED,
                                 SDL_WINDOWPOS_CENTERED,
                                 config.window_width * config.scale_factor,
                                 config.window_height * config.scale_factor, 0);

  if (!sdl->window) {
    SDL_Log("Could not create SDL window! %s\n", SDL_GetError());
    return false;
  }

  sdl->renderer = SDL_CreateRenderer(sdl->window, -1, SDL_RENDERER_ACCELERATED);

  if (!sdl->renderer) {
    SDL_Log("Could not create SDL renderer! %s\n", SDL_GetError());
    return false;
  }

  return true;
}

bool init_chip8(chip8_t *chip8) {
  chip8->state = RUNNING;
  return true;
}

// Set up intial config
bool set_config_from_args(config_t *config, const int argc, const char **argv) {
  // Set defaults
  *config = (config_t){
      .window_width = 64,
      .window_height = 32,
      .foreground_color = 0xFFFFFFFF, // white
      .background_color = 0x00FF00FF, // green
      .scale_factor = 20,
  };

  // Override defaults from passed in args
  for (size_t i = 1; i < (size_t)argc; i++) {
    (void)argv[i];
  }

  return true;
}

void final_cleanup(const sdl_t sdl) {
  SDL_DestroyRenderer(sdl.renderer);
  SDL_DestroyWindow(sdl.window);
  SDL_Quit(); // Shut down SDL
}

// Clear screen to background color
void clear_screen(const sdl_t sdl, const config_t config) {
  const uint8_t r = (config.background_color >> 24) & 0xFF;
  const uint8_t g = (config.background_color >> 16) & 0xFF;
  const uint8_t b = (config.background_color >> 8) & 0xFF;
  const uint8_t a = (config.background_color >> 0) & 0xFF;

  SDL_SetRenderDrawColor(sdl.renderer, r, g, b, a);
  SDL_RenderClear(sdl.renderer);
}

// Update screen with changes
void update_screen(const sdl_t sdl) { SDL_RenderPresent(sdl.renderer); }

void handle_input(chip8_t *chip8) {
  SDL_Event event;

  while (SDL_PollEvent(&event)) {
    switch (event.type) {
    case SDL_QUIT:
      chip8->state = QUIT;
      break;
    case SDL_KEYDOWN:
      switch (event.key.keysym.sym) {
      case SDLK_ESCAPE:
        chip8->state = QUIT;
        return;
      default:
        break;
      }
      break;
    default:
      break;
    }
  }
}

int main(int argc, char **argv) {
  // Configure emulator
  config_t config = {0};
  if (!set_config_from_args(&config, argc, (const char **)argv))
    exit(EXIT_FAILURE);

  // Initialize SDL
  sdl_t sdl = {0};
  if (!init_sdl(&sdl, config))
    exit(EXIT_FAILURE);

  // Initialize CHIP8 Machine
  chip8_t chip8 = {0};
  if (!init_chip8(&chip8))
    exit(EXIT_FAILURE);

  // Main emulator loop
  while (chip8.state != QUIT) {
    // Handle user input
    handle_input(&chip8);

    // Get_time();
    // Emulate CHIP8 Instructions
    // Get_time() elapsed since last get_time();
    // Delay for approximately 60hz/60fps (16.67ms) or (16.sixseven ms)
    // SDL_Delay(16 - actual time elapsed);
    SDL_Delay(16);

    // Clear screen to background color before updating
    clear_screen(sdl, config);

    // Update window with changes
    update_screen(sdl);
  }

  // Cleanup
  final_cleanup(sdl);

  exit(EXIT_SUCCESS);
}
