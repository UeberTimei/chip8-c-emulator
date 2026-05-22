#include <arm_neon.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "SDL.h"

// SDL Container object
typedef struct {
  SDL_Window *window;
  SDL_Renderer *renderer;
  SDL_AudioSpec want, have;
  SDL_AudioDeviceID device_id;
} sdl_t;

// Emulator configuration object
typedef struct {
  uint32_t window_width;
  uint32_t window_height;
  uint32_t foreground_color;
  uint32_t background_color;
  uint32_t scale_factor;
  bool pixel_outlines;
  uint32_t clock_speed;
  uint32_t square_wave_freq;
  uint32_t audio_sample_rate;
  int16_t volume;
  float color_lerp_rate;
  bool display_wait;
} config_t;

// Emulator states
typedef enum {
  QUIT,
  RUNNING,
  PAUSED,
} emulator_state_t;

// CHIP8 Instruction format
typedef struct {
  uint16_t opcode;
  uint16_t NNN; // 12 bit address/constant
  uint8_t NN;   // 8 bit constant
  uint8_t N;    // 4 bit constant
  uint8_t X;    // 4 bit register identifier
  uint8_t Y;    // 4 bit register identifier
} instruction_t;

// CHIP8 Machine object
typedef struct {
  emulator_state_t state;
  uint8_t ram[4096];
  bool display_buffer[64 * 32];  // Emulate original CHIP8 resolution pixels
  uint32_t pixel_color[64 * 32]; // CHIP8 pixel colors to draw
  uint16_t stack[12];            // Subroutine stack
  uint16_t *stack_ptr;           // Stack pointer
  uint8_t V[16];                 // Data registers V0-VF
  uint16_t I;                    // Index register
  uint16_t PC;                   // Program counter
  uint8_t delay_timer;           // Decrements at 60Hz when > 0
  uint8_t sound_timer;           // Decrements at 60Hz and plays tone when > 0
  bool keypad[16];               // Hexadecimal keypad 0x0-0xF
  char *rom_name;                // Name of the loaded ROM file
  instruction_t instruction;     // Currently executing instruction
  bool draw;                     // Update screen yes/no
  bool display_wait_triggered; // Halt execution for the frame after sprite draw
} chip8_t;

uint32_t color_lerp(const uint32_t start_color, const uint32_t end_color,
                    const float t) {
  const uint8_t s_r = (start_color >> 24) & 0xFF;
  const uint8_t s_g = (start_color >> 16) & 0xFF;
  const uint8_t s_b = (start_color >> 8) & 0xFF;
  const uint8_t s_a = (start_color >> 0) & 0xFF;

  const uint8_t e_r = (end_color >> 24) & 0xFF;
  const uint8_t e_g = (end_color >> 16) & 0xFF;
  const uint8_t e_b = (end_color >> 8) & 0xFF;
  const uint8_t e_a = (end_color >> 0) & 0xFF;

  const uint8_t return_r = ((1 - t) * s_r) + (t * e_r);
  const uint8_t return_g = ((1 - t) * s_g) + (t * e_g);
  const uint8_t return_b = ((1 - t) * s_b) + (t * e_b);
  const uint8_t return_a = ((1 - t) * s_a) + (t * e_a);

  return ((return_r << 24) | (return_g << 16) | (return_b << 8) | return_a);
}

void audio_callback(void *userdata, uint8_t *stream, int len) {
  config_t *config = (config_t *)userdata;

  int16_t *audio_data = (int16_t *)stream;
  static uint32_t running_sample_index = 0;
  const int32_t square_wave_period =
      config->audio_sample_rate / config->square_wave_freq;
  const int32_t half_square_wave_period = square_wave_period / 2;

  for (int i = 0; i < len / 2; i++) {
    audio_data[i] = ((running_sample_index++ / half_square_wave_period) % 2)
                        ? config->volume
                        : -config->volume;
  }
}

bool init_sdl(sdl_t *sdl, const config_t *config) {
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
    SDL_Log("Could not initialize SDL subsystems! %s\n", SDL_GetError());
    return false;
  }

  sdl->window = SDL_CreateWindow(
      "UeberCHIP-8 Emulator", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
      config->window_width * config->scale_factor,
      config->window_height * config->scale_factor, 0);

  if (!sdl->window) {
    SDL_Log("Could not create SDL window! %s\n", SDL_GetError());
    return false;
  }

  sdl->renderer = SDL_CreateRenderer(sdl->window, -1, SDL_RENDERER_ACCELERATED);

  if (!sdl->renderer) {
    SDL_Log("Could not create SDL renderer! %s\n", SDL_GetError());
    return false;
  }

  sdl->want = (SDL_AudioSpec){
      .freq = 44100,          // 41100hz "CD" quality
      .format = AUDIO_S16LSB, // signed 16-bit little-endian samples
      .channels = 1,          // mono audio
      .samples = 512,
      .callback = audio_callback,
      .userdata = (void *)config,
  };

  // Open audio device and check we got what we wanted
  sdl->device_id = SDL_OpenAudioDevice(NULL, 0, &sdl->want, &sdl->have,
                                       SDL_AUDIO_ALLOW_FORMAT_CHANGE);

  if (sdl->device_id == 0) {
    SDL_Log("Could not open audio device! %s\n", SDL_GetError());
    return false;
  }

  if ((sdl->want.format != sdl->have.format) ||
      (sdl->want.channels != sdl->have.channels)) {
    SDL_Log("Could not get desired audio spec! \n");
    return false;
  }

  SDL_PauseAudioDevice(sdl->device_id, 1); // Start audio device paused

  return true;
}

bool init_chip8(chip8_t *chip8, const config_t config, const char *rom_name) {
  const uint32_t entry_point = 0x200; // CHIP8 Roms will be loaded to 0x200
  const uint8_t font[] = {
      0xF0, 0x90, 0x90, 0x90, 0xF0, // 0
      0x20, 0x60, 0x20, 0x20, 0x70, // 1
      0xF0, 0x10, 0xF0, 0x80, 0xF0, // 2
      0xF0, 0x10, 0xF0, 0x10, 0xF0, // 3
      0x90, 0x90, 0xF0, 0x10, 0x10, // 4
      0xF0, 0x80, 0xF0, 0x10, 0xF0, // 5
      0xF0, 0x80, 0xF0, 0x80, 0xF0, // 6
      0xF0, 0x10, 0x20, 0x40, 0x40, // 7
      0xF0, 0x90, 0xF0, 0x90, 0xF0, // 8
      0xF0, 0x90, 0xF0, 0x10, 0xF0, // 9
      0xF0, 0x90, 0xF0, 0x90, 0x90, // A
      0xE0, 0x90, 0xE0, 0x90, 0xE0, // B
      0xF0, 0x80, 0x80, 0x80, 0xF0, // C
      0xE0, 0x90, 0x90, 0x90, 0xE0, // D
      0xF0, 0x80, 0xF0, 0x80, 0xF0, // E
      0xF0, 0x80, 0xF0, 0x80, 0x80  // F
  };

  // Initialize CHIP8 machine
  memset(chip8, 0, sizeof(chip8_t));

  // Load font
  memcpy(&chip8->ram[0], font, sizeof(font));

  // Load ROM
  FILE *rom = fopen(rom_name, "rb");

  if (!rom) {
    SDL_Log("Could not open ROM file! %s\n", SDL_GetError());
    return false;
  }

  // Open ROM file
  fseek(rom, 0, SEEK_END);
  const size_t rom_size = ftell(rom);
  const size_t max_size = sizeof(chip8->ram) - entry_point;
  rewind(rom);

  if (rom_size > max_size) {
    SDL_Log("ROM file %s is too large! Rom size: %zu, Max size allowed: %zu\n",
            rom_name, rom_size, max_size);
    return false;
  }

  // Load ROM
  if (fread(&chip8->ram[entry_point], rom_size, 1, rom) != 1) {
    SDL_Log("Failed to read ROM file! %s\n", SDL_GetError());
    return false;
  }
  fclose(rom);

  // Set chip8 machine defaults
  chip8->state = RUNNING;  // Default machine state to on/running
  chip8->PC = entry_point; // Start program counter at ROM entry point
  chip8->rom_name = (char *)rom_name;
  chip8->stack_ptr = &chip8->stack[0];
  memset(&chip8->pixel_color[0], config.background_color,
         sizeof chip8->pixel_color);

  return true;
}

// Set up initial config and return the ROM file name
const char *set_config_from_args(config_t *config, const int argc,
                                 const char **argv) {
  // Set defaults
  *config = (config_t){
      .window_width = 64,
      .window_height = 32,
      .foreground_color = 0xFFFFFFFF, // white
      .background_color = 0x000000FF, // black
      .scale_factor = 20,
      .pixel_outlines = true,
      .clock_speed = 700,
      .square_wave_freq = 440,    // 440hz for middle A
      .audio_sample_rate = 44100, // CD quality audio
      .volume = 3000,
      .color_lerp_rate = 0.7, // between 0.0 and 1.0
      .display_wait = true,
  };

  const char *rom_name = NULL;

  // Override defaults from passed in args
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--no-display-wait") == 0 ||
        strcmp(argv[i], "-ndw") == 0) {
      config->display_wait = false;
    } else if (strcmp(argv[i], "--display-wait") == 0 ||
               strcmp(argv[i], "-dw") == 0) {
      config->display_wait = true;
    } else if (strcmp(argv[i], "--clock") == 0 || strcmp(argv[i], "-c") == 0) {
      if (i + 1 < argc) {
        config->clock_speed = atoi(argv[++i]);
      }
    } else if (argv[i][0] != '-') {
      rom_name = argv[i];
    }
  }

  return rom_name;
}

void final_cleanup(const sdl_t sdl) {
  SDL_DestroyRenderer(sdl.renderer);
  SDL_DestroyWindow(sdl.window);
  SDL_CloseAudioDevice(sdl.device_id);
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
void update_screen(const sdl_t sdl, const config_t config, chip8_t *chip8) {
  SDL_Rect rectangle = {
      .x = 0, .y = 0, .w = config.scale_factor, .h = config.scale_factor};

  // Grab color values to draw
  // const uint8_t foreground_r = (config.foreground_color >> 24) & 0xFF;
  // const uint8_t foreground_g = (config.foreground_color >> 16) & 0xFF;
  // const uint8_t foreground_b = (config.foreground_color >> 8) & 0xFF;
  // const uint8_t foreground_a = (config.foreground_color >> 0) & 0xFF;

  const uint8_t background_r = (config.background_color >> 24) & 0xFF;
  const uint8_t background_g = (config.background_color >> 16) & 0xFF;
  const uint8_t background_b = (config.background_color >> 8) & 0xFF;
  const uint8_t background_a = (config.background_color >> 0) & 0xFF;

  // Loop through display pixels, draw a rectangle per pixel to the SDL window
  for (uint32_t i = 0; i < sizeof chip8->display_buffer; i++) {
    // Translate 1D index i value to 2D X/Y coordinates
    // X = i % window width
    // Y = i / window width
    rectangle.x = (i % config.window_width) * config.scale_factor;
    rectangle.y = (i / config.window_width) * config.scale_factor;

    if (chip8->display_buffer[i]) {
      // Pixel is on, draw foreground color
      if (chip8->pixel_color[i] != config.foreground_color) {
        chip8->pixel_color[i] =
            color_lerp(chip8->pixel_color[i], config.foreground_color,
                       config.color_lerp_rate);
      }

      const uint8_t r = (chip8->pixel_color[i] >> 24) & 0xFF;
      const uint8_t g = (chip8->pixel_color[i] >> 16) & 0xFF;
      const uint8_t b = (chip8->pixel_color[i] >> 8) & 0xFF;
      const uint8_t a = (chip8->pixel_color[i] >> 0) & 0xFF;

      SDL_SetRenderDrawColor(sdl.renderer, r, g, b, a);
      SDL_RenderFillRect(sdl.renderer, &rectangle);

      // If user wants pixel outlines, draw a black rect around the pixel
      if (config.pixel_outlines) {
        SDL_SetRenderDrawColor(sdl.renderer, background_r, background_g,
                               background_b, background_a);
        SDL_RenderDrawRect(sdl.renderer, &rectangle);
      }
    } else {
      if (chip8->pixel_color[i] != config.background_color) {
        chip8->pixel_color[i] =
            color_lerp(chip8->pixel_color[i], config.background_color,
                       config.color_lerp_rate);
      }

      const uint8_t r = (chip8->pixel_color[i] >> 24) & 0xFF;
      const uint8_t g = (chip8->pixel_color[i] >> 16) & 0xFF;
      const uint8_t b = (chip8->pixel_color[i] >> 8) & 0xFF;
      const uint8_t a = (chip8->pixel_color[i] >> 0) & 0xFF;

      // Pixel is off, draw background color
      SDL_SetRenderDrawColor(sdl.renderer, r, g, b, a);
      SDL_RenderFillRect(sdl.renderer, &rectangle);
    }
  }
  SDL_RenderPresent(sdl.renderer);
}

void update_timers(const sdl_t sdl, chip8_t *chip8) {
  if (chip8->delay_timer > 0)
    chip8->delay_timer--;
  if (chip8->sound_timer > 0) {
    chip8->sound_timer--;
    SDL_PauseAudioDevice(sdl.device_id, 0);
  } else {
    SDL_PauseAudioDevice(sdl.device_id, 1);
  }
}

// CHIP8 keypad colemak
// 123C         1234
// 456D         qwfp
// 789E         arst
// A0BF         zxcv
void handle_input(chip8_t *chip8, config_t *config) {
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
      case SDLK_SPACE:
        if (chip8->state == RUNNING) {
          chip8->state = PAUSED; // Pause
          puts("========== PAUSED ==========");
        } else {
          chip8->state = RUNNING; // Resume
          puts("========== RUNNNING ==========");
        }
        break;

      case SDLK_EQUALS:
        // Reset CHIP8 machine for the current ROM
        init_chip8(chip8, *config, chip8->rom_name);
        break;

      case SDLK_o:
        config->display_wait = !config->display_wait;
        printf("Display wait quirk: %s\n", config->display_wait ? "ON" : "OFF");
        break;

      case SDLK_n:
        // Decrease color lerp rate
        if (config->color_lerp_rate > 0.1) {
          config->color_lerp_rate -= 0.1;
          printf("\nColor lerp rate: %.1f\n", config->color_lerp_rate);
        }
        break;

      case SDLK_e:
        // Increase color lerp rate
        if (config->color_lerp_rate < 1.0) {
          config->color_lerp_rate += 0.1;
          printf("\nColor lerp rate: %.1f\n", config->color_lerp_rate);
        }
        break;

      case SDLK_l:
        // Decrease volume
        if (config->volume > 0)
          config->volume -= 500;
        printf("Volume: %d\n", config->volume);
        break;

      case SDLK_u:
        // Increase volume
        if (config->volume < INT16_MAX)
          config->volume += 500;
        printf("Volume: %d\n", config->volume);
        break;

      case SDLK_1:
        chip8->keypad[0x1] = true;
        break;
      case SDLK_2:
        chip8->keypad[0x2] = true;
        break;
      case SDLK_3:
        chip8->keypad[0x3] = true;
        break;
      case SDLK_4:
        chip8->keypad[0xC] = true;
        break;

      case SDLK_q:
        chip8->keypad[0x4] = true;
        break;
      case SDLK_w:
        chip8->keypad[0x5] = true;
        break;
      case SDLK_f:
        chip8->keypad[0x6] = true;
        break;
      case SDLK_p:
        chip8->keypad[0xD] = true;
        break;

      case SDLK_a:
        chip8->keypad[0x7] = true;
        break;
      case SDLK_r:
        chip8->keypad[0x8] = true;
        break;
      case SDLK_s:
        chip8->keypad[0x9] = true;
        break;
      case SDLK_t:
        chip8->keypad[0xE] = true;
        break;

      case SDLK_z:
        chip8->keypad[0xA] = true;
        break;
      case SDLK_x:
        chip8->keypad[0x0] = true;
        break;
      case SDLK_c:
        chip8->keypad[0xB] = true;
        break;
      case SDLK_v:
        chip8->keypad[0xF] = true;
        break;

      default:
        break;
      }
      break;

    case SDL_KEYUP:
      switch (event.key.keysym.sym) {
      case SDLK_1:
        chip8->keypad[0x1] = false;
        break;
      case SDLK_2:
        chip8->keypad[0x2] = false;
        break;
      case SDLK_3:
        chip8->keypad[0x3] = false;
        break;
      case SDLK_4:
        chip8->keypad[0xC] = false;
        break;

      case SDLK_q:
        chip8->keypad[0x4] = false;
        break;
      case SDLK_w:
        chip8->keypad[0x5] = false;
        break;
      case SDLK_f:
        chip8->keypad[0x6] = false;
        break;
      case SDLK_p:
        chip8->keypad[0xD] = false;
        break;

      case SDLK_a:
        chip8->keypad[0x7] = false;
        break;
      case SDLK_r:
        chip8->keypad[0x8] = false;
        break;
      case SDLK_s:
        chip8->keypad[0x9] = false;
        break;
      case SDLK_t:
        chip8->keypad[0xE] = false;
        break;

      case SDLK_z:
        chip8->keypad[0xA] = false;
        break;
      case SDLK_x:
        chip8->keypad[0x0] = false;
        break;
      case SDLK_c:
        chip8->keypad[0xB] = false;
        break;
      case SDLK_v:
        chip8->keypad[0xF] = false;
        break;

      default:
        break;
      }
      break;
    default:
      break;
    }
  }
}

#ifdef DEBUG

void print_debug_info(const chip8_t *chip8) {
  printf("Address: 0x%04X, Opcode: 0x%04X Description: ", chip8->PC - 2,
         chip8->instruction.opcode);
  switch ((chip8->instruction.opcode >> 12) & 0x0F) {
  case 0x00:
    if (chip8->instruction.NN == 0xE0) {
      // Clear display
      printf("Clear Display\n");
    } else if (chip8->instruction.opcode == 0xEE) {
      // Return from subroutine
      // "pop"
      // Set PC to last address on subroutine stack so that next opcode will be
      // gotten from that address
      printf("Return from subroutine to address 0x%04X\n",
             *(chip8->stack_ptr - 1));
    } else {
      printf("Unimplemented opcode\n");
    }
    break;
  case 0x01:
    // Jump to address NNN
    printf("Jump to address 0x%04X\n", chip8->instruction.NNN);
    break;
  case 0x02:
    // Call subroutine at NNN
    // "push"
    // Store current address to return to on subroutine stack and
    // set PC to subroutine address so that next opcode is gotten
    // from there
    printf("Call subroutine at address 0x%04X\n", chip8->instruction.NNN);
    break;
  case 0x03:
    // Skip next instruction if VX == NN
    printf("Skip next instruction because V%X (0x%02X) == 0x%02X\n",
           chip8->instruction.X, chip8->V[chip8->instruction.X],
           chip8->instruction.NN);
    break;
  case 0x04:
    // Skip next instruction if VX != NN
    printf("Skip next instruction because V%X (0x%02X) != 0x%02X\n",
           chip8->instruction.X, chip8->V[chip8->instruction.X],
           chip8->instruction.NN);
    break;
  case 0x05:
    // Skip next instruction if VX == VY
    printf("Skip next instruction because V%X (0x%02X) == V%X (0x%02X)\n",
           chip8->instruction.X, chip8->V[chip8->instruction.X],
           chip8->instruction.Y, chip8->V[chip8->instruction.Y]);
    break;
  case 0x06:
    // Set register VX to NN
    printf("Set register V%X to 0x%02X\n", chip8->instruction.X,
           chip8->instruction.NN);
    break;
  case 0x07:
    // Set register VX += NN
    printf("Add to register V%X, from 0x%02X to 0x%02X\n", chip8->instruction.X,
           chip8->V[chip8->instruction.X],
           chip8->V[chip8->instruction.X] + chip8->instruction.NN);
    break;
  case 0x08: {
    switch (chip8->instruction.N) {
    case 0x0:
      // Set register VX = VY
      printf("Set register V%X to V%X (0x%02X)\n", chip8->instruction.X,
             chip8->instruction.Y, chip8->V[chip8->instruction.Y]);
      break;
    case 0x1:
      // Set register VX |= VY
      printf("Set register V%X to (0x%02X | 0x%02X) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X],
             chip8->V[chip8->instruction.Y], chip8->V[chip8->instruction.X]);
      break;
    case 0x2:
      // Set register VX &= VY
      printf("Set register V%X to (0x%02X & 0x%02X) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X],
             chip8->V[chip8->instruction.Y], chip8->V[chip8->instruction.X]);
      break;
    case 0x3:
      // Set register VX ^= VY
      printf("Set register V%X to (0x%02X ^ 0x%02X) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X],
             chip8->V[chip8->instruction.Y], chip8->V[chip8->instruction.X]);
      break;
    case 0x4:
      // Set register VX += VY (no carry)
      printf("Set register V%X to (0x%02X + 0x%02X) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X],
             chip8->V[chip8->instruction.Y], chip8->V[chip8->instruction.X]);
      break;
    case 0x5:
      // Set register VX -= VY (no borrow)
      printf("Set register V%X to (0x%02X - 0x%02X) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X],
             chip8->V[chip8->instruction.Y], chip8->V[chip8->instruction.X]);
      break;
    case 0x6:
      // Set register VX = VX >> 1 (no carry)
      printf("Set register V%X to (0x%02X >> 1) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X],
             chip8->V[chip8->instruction.X] >> 1);
      break;
    case 0x7:
      // Set register VX = VY - VX (no borrow)
      printf("Set register V%X to (0x%02X - 0x%02X) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.Y],
             chip8->V[chip8->instruction.X], chip8->V[chip8->instruction.X]);
      break;
    case 0xE:
      // Set register VX = VX << 1 (no carry)
      printf("Set register V%X to (0x%02X << 1) = 0x%02X\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X],
             chip8->V[chip8->instruction.X] << 1);
      break;
    default:
      // Wrong/unimplemented opcode
      printf("Wrong/unimplemented opcode");
      break;
    }
    break;
  }
  case 0x09:
    printf("If register V%X (0x%02X) != register V%X (0x%02X) skip next "
           "instruction\n",
           chip8->instruction.X, chip8->V[chip8->instruction.X],
           chip8->instruction.Y, chip8->V[chip8->instruction.Y]);
    break;
  case 0x0A:
    // Set index register I to NNN
    printf("Set index register I to 0x%04X\n", chip8->instruction.NNN);
    break;
  case 0x0B:
    // PC = V0 + NNN
    printf("PC = V0 (0x%02X) + NNN (0x%03X) = 0x%03X\n", chip8->V[0],
           chip8->instruction.NNN, chip8->PC);
    break;
  case 0x0C:
    // Set register VX = random byte AND NN
    printf("Set register V%X to (rand() & 0x%02X) = 0x%02X\n",
           chip8->instruction.X, chip8->instruction.NN,
           chip8->V[chip8->instruction.X]);
    break;
  case 0x0D:
    // Draw sprite at VX,VY with height N
    printf("Draw N (%u) height sprite at coords V%X (0x%02X), V%X (0x%02X) \n"
           "from memory location I (0x%04X), Set VF = 1 if any pixels are "
           "turned off\n",
           chip8->instruction.N, chip8->instruction.X,
           chip8->V[chip8->instruction.X], chip8->instruction.Y,
           chip8->V[chip8->instruction.Y], chip8->I);
    break;
  case 0x0E: {
    switch (chip8->instruction.NN) {
    case 0x9E:
      // if (key() == Vx)
      if (chip8->keypad[chip8->V[chip8->instruction.X]]) {
        printf("If register V%X (0x%02X) == key, skip next instruction\n",
               chip8->instruction.X, chip8->V[chip8->instruction.X]);
      }
      break;
    case 0xA1:
      // if (key() != Vx)
      if (!chip8->keypad[chip8->V[chip8->instruction.X]]) {
        printf("If register V%X (0x%02X) != key, skip next instruction\n",
               chip8->instruction.X, chip8->V[chip8->instruction.X]);
      }
      break;
    default:
      break;
    }
    break;
  }
  case 0x0F: {
    switch (chip8->instruction.NN) {
    case 0x07:
      printf("Set register V%X to delay timer (0x%02X)\n", chip8->instruction.X,
             chip8->delay_timer);
      break;
    case 0x0A:
      printf("Wait for key press and store in register V%X\n",
             chip8->instruction.X);
      break;
    case 0x15:
      printf("Set delay timer to V%X (0x%02X)\n", chip8->instruction.X,
             chip8->V[chip8->instruction.X]);
      break;
    case 0x18:
      printf("Set sound timer to V%X (0x%02X)\n", chip8->instruction.X,
             chip8->V[chip8->instruction.X]);
      break;
    case 0x1E:
      printf("Add V%X (0x%02X) to index register I (0x%04X)\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X], chip8->I);
      break;
    case 0x29:
      printf("Set index register I to sprite address of V%X (0x%02X)\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X]);
      break;
    case 0x33:
      printf("Store BCD representation of V%X (0x%02X) at memory I (0x%04X)\n",
             chip8->instruction.X, chip8->V[chip8->instruction.X], chip8->I);
      break;
    case 0x55:
      printf(
          "Store registers V0 through V%X in memory starting at I (0x%04X)\n",
          chip8->instruction.X, chip8->I);
      break;
    case 0x65:
      printf(
          "Read registers V0 through V%X from memory starting at I (0x%04X)\n",
          chip8->instruction.X, chip8->I);
      break;
    default:
      printf("Unimplemented opcode\n");
      break;
    }
    break;
  }

  default:
    printf("Unimplemented opcode\n");
    break;
  }
}

#endif

// Emulate one CHIP8 instruction
void emulate_instruction(chip8_t *chip8, const config_t config) {
  // Get next opcode from ram
  chip8->instruction.opcode =
      (chip8->ram[chip8->PC] << 8) | chip8->ram[chip8->PC + 1];
  chip8->PC += 2; // Pre-increment PC for next opcode

  // Fill out current instruction format
  chip8->instruction.NNN = chip8->instruction.opcode & 0x0FFF;
  chip8->instruction.NN = chip8->instruction.opcode & 0x00FF;
  chip8->instruction.N = chip8->instruction.opcode & 0x0F;
  chip8->instruction.X = (chip8->instruction.opcode >> 8) & 0x0F;
  chip8->instruction.Y = (chip8->instruction.opcode >> 4) & 0x0F;

#ifdef DEBUG
  print_debug_info(chip8);
#endif

  // Emulate opcode
  switch ((chip8->instruction.opcode >> 12) & 0x0F) {
  case 0x00:
    if (chip8->instruction.NN == 0xE0) {
      // Clear display
      memset(&chip8->display_buffer, 0, sizeof(chip8->display_buffer));
      chip8->draw = true;
    } else if (chip8->instruction.opcode == 0xEE) {
      // Return from subroutine
      // "pop"
      // Set PC to last address on subroutine stack so that next opcode will be
      // gotten from that address
      chip8->PC = *--chip8->stack_ptr;
    } else {
      // Unimplemented opcode 0xNNN
      printf("Unimplemented opcode\n");
    }
    break;
  case 0x01:
    // Jump to address NNN
    chip8->PC = chip8->instruction.NNN;
    break;
  case 0x02:
    // Call subroutine at NNN
    // "push"
    // Store current address to return to on subroutine stack and
    // set PC to subroutine address so that next opcode is gotten
    // from there
    *chip8->stack_ptr++ = chip8->PC;
    chip8->PC = chip8->instruction.NNN;
    break;
  case 0x03:
    // Skip next instruction if VX == NN
    if (chip8->V[chip8->instruction.X] == chip8->instruction.NN) {
      chip8->PC += 2;
    }
    break;
  case 0x04:
    // Skip next instruction if VX != NN
    if (chip8->V[chip8->instruction.X] != chip8->instruction.NN) {
      chip8->PC += 2;
    }
    break;
  case 0x05:
    // Skip next instruction if VX == VY
    if (chip8->instruction.N != 0)
      break; // Wrong opcode
    if (chip8->V[chip8->instruction.X] == chip8->V[chip8->instruction.Y]) {
      chip8->PC += 2;
    }
    break;
  case 0x06:
    // Set register VX to NN
    chip8->V[chip8->instruction.X] = chip8->instruction.NN;
    break;
  case 0x07:
    // Set register VX += NN
    chip8->V[chip8->instruction.X] += chip8->instruction.NN;
    break;
  case 0x08: {
    switch (chip8->instruction.N) {
    case 0x0:
      // Set register VX = VY
      chip8->V[chip8->instruction.X] = chip8->V[chip8->instruction.Y];
      break;
    case 0x1:
      // Set register VX |= VY
      chip8->V[chip8->instruction.X] |= chip8->V[chip8->instruction.Y];
      chip8->V[0xF] = 0;
      break;
    case 0x2:
      // Set register VX &= VY
      chip8->V[chip8->instruction.X] &= chip8->V[chip8->instruction.Y];
      chip8->V[0xF] = 0;
      break;
    case 0x3:
      // Set register VX ^= VY
      chip8->V[chip8->instruction.X] ^= chip8->V[chip8->instruction.Y];
      chip8->V[0xF] = 0;
      break;
    case 0x4: {
      // Set register VX += VY, VF = 1 if overflow
      bool carry = ((uint16_t)chip8->V[chip8->instruction.X] +
                    chip8->V[chip8->instruction.Y]) > 255;
      chip8->V[chip8->instruction.X] += chip8->V[chip8->instruction.Y];
      chip8->V[0xF] = carry ? 1 : 0;
      break;
    }
    case 0x5: {
      // Set register VX -= VY, VF = 1 if no borrow (Vx >= Vy)
      bool no_borrow =
          chip8->V[chip8->instruction.X] >= chip8->V[chip8->instruction.Y];
      chip8->V[chip8->instruction.X] -= chip8->V[chip8->instruction.Y];
      chip8->V[0xF] = no_borrow ? 1 : 0;
      break;
    }
    case 0x6: {
      // Set register VX = VY >> 1, VF = LSB of VY before shift (always copies VY to VX and shifts)
      uint8_t val = chip8->V[chip8->instruction.Y];
      bool lsb = val & 0x1;
      chip8->V[chip8->instruction.X] = val >> 1;
      chip8->V[0xF] = lsb ? 1 : 0;
      break;
    }
    case 0x7: {
      // Set register VX = VY - VX, VF = 1 if no borrow (Vy >= Vx)
      bool no_borrow =
          chip8->V[chip8->instruction.Y] >= chip8->V[chip8->instruction.X];
      chip8->V[chip8->instruction.X] =
          chip8->V[chip8->instruction.Y] - chip8->V[chip8->instruction.X];
      chip8->V[0xF] = no_borrow ? 1 : 0;
      break;
    }
    case 0xE: {
      // Set register VX = VY << 1, VF = MSB of VY before shift (always copies VY to VX and shifts)
      uint8_t val = chip8->V[chip8->instruction.Y];
      bool msb = (val >> 7) & 0x1;
      chip8->V[chip8->instruction.X] = val << 1;
      chip8->V[0xF] = msb ? 1 : 0;
      break;
    }
    default:
      // Wrong/unimplemented opcode
      break;
    }
    break;
  }
  case 0x09:
    // if (Vx != Vy)
    if (chip8->V[chip8->instruction.X] != chip8->V[chip8->instruction.Y])
      chip8->PC += 2;
    break;
  case 0x0A:
    // Set index register I to NNN
    chip8->I = chip8->instruction.NNN;
    break;
  case 0x0B:
    // PC = V0 + NNN
    chip8->PC = chip8->V[0x0] + chip8->instruction.NNN;
    break;
  case 0x0C:
    chip8->V[chip8->instruction.X] = (rand() % 256) & chip8->instruction.NN;
    break;
  case 0x0D: {
    // Draw N-height sprite at cords X,Y; Read from memory location I;
    // Screen pixels are XOR'd with sprite bits,
    // VF (Carry flag) is set if any screen pixels are set off; This is useful
    // for collision detection or other reasons.

    uint8_t X_coordinate = chip8->V[chip8->instruction.X] % config.window_width;
    uint8_t Y_coordinate =
        chip8->V[chip8->instruction.Y] % config.window_height;
    const uint8_t original_X = X_coordinate;

    chip8->V[0xF] = 0; // Initialize carry flag to 0

    // Loop over all N rows of the sprite
    for (uint8_t i = 0; i < chip8->instruction.N; i++) {
      // Get next byte/row of sprite data
      const uint8_t sprite_data = chip8->ram[chip8->I + i];
      X_coordinate = original_X;

      for (int8_t j = 7; j >= 0; j--) {
        // If the srite pixel and display pixel are on, then set carry flag
        bool *pixel =
            &chip8->display_buffer[Y_coordinate * config.window_width +
                                   X_coordinate];
        const bool sprite_bit = sprite_data & (1 << j);

        if (sprite_bit && *pixel) {
          chip8->V[0xF] = 1; // Set carry flag
        }

        // XOR display pixel with sprite pixel/bit
        *pixel ^= sprite_bit;

        // Stop drawing if hit right edge of screen
        if (++X_coordinate >= config.window_width)
          break;
      }
      // Stop drawing if hit bottom edge of screen
      if (++Y_coordinate >= config.window_height)
        break;
    }

    chip8->draw = true;
    if (config.display_wait) {
      chip8->display_wait_triggered = true;
    }

    break;
  }
  case 0x0E: {
    switch (chip8->instruction.NN) {
    case 0x9E:
      // if (key() == Vx)
      if (chip8->keypad[chip8->V[chip8->instruction.X]])
        chip8->PC += 2;
      break;
    case 0xA1:
      // if (key() != Vx)
      if (!chip8->keypad[chip8->V[chip8->instruction.X]])
        chip8->PC += 2;
      break;
    default:
      break;
    }
    break;
  }

  case 0x0F:
    switch (chip8->instruction.NN) {
    case 0x07:
      // Vx = get_delay()
      chip8->V[chip8->instruction.X] = chip8->delay_timer;
      break;
    case 0x0A: {
      // Vx = get_key()
      bool any_key_pressed = false;
      for (uint8_t i = 0; i < sizeof chip8->keypad; i++) {
        if (chip8->keypad[i]) {
          chip8->V[chip8->instruction.X] = i;
          any_key_pressed = true;
          break;
        }
      }
      if (!any_key_pressed)
        chip8->PC -= 2;
      break;
    }
    case 0x15:
      // delay_timer(Vx)
      chip8->delay_timer = chip8->V[chip8->instruction.X];
      break;
    case 0x18:
      // sound_timer(Vx)
      chip8->sound_timer = chip8->V[chip8->instruction.X];
      break;
    case 0x1E:
      // I += Vx
      chip8->I += chip8->V[chip8->instruction.X];
      break;
    case 0x29:
      // I = sprite_addr[Vx]
      chip8->I = chip8->V[chip8->instruction.X] * 5;
      break;
    case 0x33: {
      // set_BCD(Vx)
      // *(I+0) = BCD(3);
      // *(I+1) = BCD(2);
      // *(I+2) = BCD(1);
      uint8_t bcd = chip8->V[chip8->instruction.X];
      chip8->ram[chip8->I + 0x2] = bcd % 10;
      bcd /= 10;
      chip8->ram[chip8->I + 0x1] = bcd % 10;
      bcd /= 10;
      chip8->ram[chip8->I + 0x0] = bcd;
      break;
    }
    case 0x55:
      // reg_dump(Vx, &I)
      for (uint8_t i = 0; i <= chip8->instruction.X; i++) {
        chip8->ram[chip8->I + i] = chip8->V[i];
      }
      chip8->I += chip8->instruction.X + 1;
      break;
    case 0x65:
      // reg_load(Vx, &I)
      for (uint8_t i = 0; i <= chip8->instruction.X; i++) {
        chip8->V[i] = chip8->ram[chip8->I + i];
      }
      chip8->I += chip8->instruction.X + 1;
      break;
    }
    break;

  default:
    break;
  }
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "Usage: %s <rom_name>\n", argv[0]);
    exit(EXIT_FAILURE);
  }

  // Configure emulator
  config_t config = {0};
  const char *rom_name =
      set_config_from_args(&config, argc, (const char **)argv);
  if (!rom_name) {
    fprintf(stderr, "Usage: %s [options] <rom_name>\n", argv[0]);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  --no-display-wait, -ndw   Disable display wait quirk\n");
    fprintf(stderr, "  --display-wait, -dw      Enable display wait quirk (default)\n");
    fprintf(stderr, "  --clock, -c <speed>      Set clock speed (default: 700)\n");
    exit(EXIT_FAILURE);
  }

  // Initialize SDL
  sdl_t sdl = {0};
  if (!init_sdl(&sdl, &config))
    exit(EXIT_FAILURE);

  // Initialize CHIP8 Machine
  chip8_t chip8 = {0};

  if (!init_chip8(&chip8, config, rom_name))
    exit(EXIT_FAILURE);

  // Seed random number generator
  srand(time(NULL));

  // Main emulator loop
  while (chip8.state != QUIT) {
    // Handle user input
    handle_input(&chip8, &config);
    if (chip8.state == PAUSED)
      continue;

    // Get_time();
    uint64_t start = SDL_GetPerformanceCounter();

    // Emulate CHIP8 Instructions
    for (uint32_t i = 0; i < (config.clock_speed / 60); i++) {
      emulate_instruction(&chip8, config);
      if (chip8.display_wait_triggered) {
        break;
      }
    }
    chip8.display_wait_triggered = false;

    // Get_time() elapsed since last get_time();
    uint64_t end = SDL_GetPerformanceCounter();

    // Delay for approximately 60hz/60fps (16.67ms) or (16.sixseven ms)
    double time_elapsed =
        (double)((end - start) * 1000) / SDL_GetPerformanceFrequency();

    // SDL_Delay(16 - actual time elapsed);
    SDL_Delay(16.67f > time_elapsed ? (16.67f - time_elapsed) : 0);

    // Update window with changes
    if (chip8.draw) {
      update_screen(sdl, config, &chip8);
      chip8.draw = false;
    }

    update_timers(sdl, &chip8);
  }

  // Cleanup
  final_cleanup(sdl);

  exit(EXIT_SUCCESS);
}
