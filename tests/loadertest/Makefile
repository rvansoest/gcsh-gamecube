ifeq ($(strip $(DEVKITPPC)),)
$(error "gebruik ./build.sh")
endif
include $(DEVKITPRO)/libogc2/gamecube_rules
TARGET := loadertest
CFLAGS := -g -O2 -Wall $(MACHDEP) -I$(LIBOGC_INC) -I../../src
LDFLAGS := -g $(MACHDEP)
LIBS := -logc -lm
all: $(TARGET).dol
main.o: main.c payload.dol
	$(CC) $(CFLAGS) -c main.c -o main.o
loader.o: ../../src/loader.c
	$(CC) $(CFLAGS) -c $< -o $@
$(TARGET).elf: main.o loader.o
	$(CC) $^ $(LDFLAGS) -L$(LIBOGC_LIB) $(LIBS) -o $@
clean:
	rm -f *.o *.elf *.dol
