# Bouwen: ./build.sh (draait deze Makefile in de devkitppc-container)
ifeq ($(strip $(DEVKITPPC)),)
$(error "DEVKITPPC niet gezet; gebruik ./build.sh")
endif
include $(DEVKITPRO)/libogc2/gamecube_rules

TARGET   := gcsh
SOURCES  := src
CFLAGS   := -MMD -MP -g -O2 -Wall $(MACHDEP) -I$(LIBOGC_INC) -Isrc -Isrc/mc
LDFLAGS  := -g $(MACHDEP) -Wl,-Map,$(TARGET).map -Wl,--wrap=EXI_GetID   # zie netlog.c
LIBS     := -lfat -lbba -logc -lm
OBJS     := $(patsubst %.c,build/%.o,$(wildcard $(SOURCES)/*.c $(SOURCES)/mc/*.c))

all: $(TARGET).dol
build/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(TARGET).elf: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -L$(LIBOGC_LIB) $(LIBS) -o $@
-include $(OBJS:.o=.d)   # header-wijzigingen leiden tot opnieuw compileren (een verouderd .o gaf een andere struct-grootte)
clean:
	rm -rf build *.elf *.dol *.map
