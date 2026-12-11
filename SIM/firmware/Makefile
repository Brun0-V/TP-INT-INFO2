# Firmware-in-the-loop: compila el firmware real contra el modelo del circuito
FW   = ../../SRC/main
U8G2 = ../../SRC/components/u8g2/csrc
CFLAGS = -O2 -Wall -I. -I$(FW) -I$(U8G2)
SRCS = sim_hw.c $(FW)/main.c $(FW)/funciones.c $(FW)/pantallas.c $(wildcard $(U8G2)/*.c)

sim_cargador: $(SRCS) $(FW)/funciones.h $(FW)/hardware.h
	$(CC) $(CFLAGS) -o $@ sim_hw.c $(FW)/main.c $(FW)/funciones.c $(FW)/pantallas.c \
	    $(patsubst %,-x c %,$(wildcard $(U8G2)/*.c)) -lm -w

clean:
	rm -f sim_cargador
