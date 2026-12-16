GCC = nspire-gcc
LD = nspire-gcc
GENZEHN = genzehn
MAKEPRG = make-prg

CFLAGS = -O2 -Wall -Wextra -Wno-format -Wno-format-truncation -std=gnu11 -include /tmp/Ndless/ndless-sdk/include/keys.h -Isrc/engine -Isrc/engine/os -Isrc/views -Isrc/utils -DEMU_VERSION=\"1.0-nspire\"
LDFLAGS = -lSDL -lm

SRCS = src/nspire_main.c \
	src/utils/g3a.c src/utils/keys.c \
	src/engine/cpu.c src/engine/mem.c src/engine/sh7305.c src/engine/audio.c \
	src/engine/r61524.c src/engine/t6k11.c src/engine/emu.c \
	src/engine/os/syscalls.c src/engine/os/syscalls_text.c src/engine/os/syscalls_keys.c \
	src/engine/os/syscalls_mcs.c src/engine/os/syscalls_bfile.c src/engine/os/syscalls_dialogs.c \
	src/engine/os/syscalls_draw.c src/engine/os/syscalls_status.c src/engine/os/syscalls_time.c \
	src/engine/os/syscalls_fx.c src/engine/os/sh3_keys.c src/engine/os/messages.c \
	src/engine/os/syscalls_system.c src/engine/os/font_data.c \
	src/engine/os/display.c src/engine/os/casio_font.c

OBJS = $(SRCS:.c=.o)
EXE = cg_emu

all: patch_stat $(EXE).tns

patch_stat: ; sed -i 's/st_mtime/st_mtim.tv_sec/g' src/engine/os/syscalls_bfile.c

%.o: %.c ; $(GCC) $(CFLAGS) -c $< -o $@

$(EXE).elf: $(OBJS) ; $(LD) $^ -o $@ $(LDFLAGS)

$(EXE).tns.zehn: $(EXE).elf ; $(GENZEHN) --input $^ --output $@ --name "cg_emu" --uses-lcd-blit true

$(EXE).tns: $(EXE).tns.zehn ; $(MAKEPRG) $^ $@

clean: ; rm -f $(OBJS) $(EXE).elf $(EXE).tns.zehn $(EXE).tns
