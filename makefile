CFLAGS=-std=c17 -Wall -Wextra -Werror

all:
	gcc chip8.c -o chip8 $(CFLAGS) `sdl2-config --cflags --libs`

debug:
	gcc chip8.c -o chip8 $(CFLAGS) `sdl2-config --cflags --libs` -DDEBUG

watch:
	nodemon -e c,h,makefile --exec "make debug && ./chip8 'IBM Logo.ch8' || exit 1"
