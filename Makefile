CC      ?= cc
CFLAGS  ?= -Os -std=gnu11 -Wall -Wextra -Wno-unused-parameter
LTO     ?= -flto
PKGS    := sdl3 sdl3-ttf sdl3-image
SDL_CFLAGS := $(shell pkg-config --cflags $(PKGS))
SDL_LIBS   := $(shell pkg-config --libs $(PKGS))

SRC := gui.c paint.c main.c
OBJ := $(SRC:.c=.o)
BIN := slopaint

EMCC     ?= emcc
WEB_DIR  := web
WEB_HTML := $(WEB_DIR)/index.html
WEB_SHELL := web_shell.html
WEB_FONTS := assets/fonts/DejaVuSans.ttf assets/fonts/DejaVuSans-Bold.ttf

.PHONY: all clean run debug web serve-web clean-web

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(LTO) $(OBJ) -o $@ $(SDL_LIBS) -lm

%.o: %.c gui.h paint.h
	$(CC) $(CFLAGS) $(LTO) $(SDL_CFLAGS) -c $< -o $@

run: $(BIN)
	./$(BIN)

debug:
	$(MAKE) clean
	$(MAKE) LTO= CFLAGS="$(CFLAGS) -DDEBUG"

web: $(WEB_HTML)

$(WEB_HTML): $(SRC) gui.h paint.h $(WEB_FONTS) $(WEB_SHELL)
	mkdir -p $(WEB_DIR)
	$(EMCC) $(SRC) -std=gnu11 -Os -flto -g0 -Wall -Wextra -Wno-unused-parameter \
		-sUSE_SDL=3 -sUSE_SDL_TTF=3 \
		-sASSERTIONS=0 -sDISABLE_EXCEPTION_THROWING=1 \
		-sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=67108864 \
		-sSINGLE_FILE=1 -sSINGLE_FILE_BINARY_ENCODE=0 -sMINIFY_HTML=0 \
		-sEXPORTED_FUNCTIONS='["_main","_slopaint_web_open","_slopaint_web_add_font","_slopaint_web_zoom","_malloc","_free"]' \
		--embed-file assets/fonts/DejaVuSans.ttf@/fonts/DejaVuSans.ttf \
		--embed-file assets/fonts/DejaVuSans-Bold.ttf@/fonts/DejaVuSans-Bold.ttf \
		--shell-file $(WEB_SHELL) \
		-o $(WEB_HTML)

serve-web: web
	python3 -m http.server 8000 --directory $(WEB_DIR)

clean-web:
	rm -rf $(WEB_DIR)

clean:
	rm -f $(OBJ) $(BIN) web/index.html
