CC      = gcc
CFLAGS  = -Wall -Wextra -std=gnu11 -g
LDLIBS  = -pthread -lrt

all: gestor_energia simulador_postos_carregamento

gestor_energia: gestor_energia.c common.h
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

simulador_postos_carregamento: simulador_postos_carregamento.c common.h
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

clean:
	rm -f gestor_energia simulador_postos_carregamento
	rm -f /tmp/pipe_carregamento /tmp/pipe_alertas

.PHONY: all clean
