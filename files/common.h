/*
 * common.h - Definições partilhadas pelos dois programas
 *            (gestor_energia e simulador_postos_carregamento)
 *
 * Tudo o que os dois programas têm de "combinar" fica aqui: caminhos dos
 * pipes, tamanho das mensagens, fator de tempo simulado, estrutura da
 * memória partilhada. Assim, se mudares um valor, mudas num só sítio.
 *
 * Nota (Go vs C): isto é o equivalente a um package comum, mas em C é um
 * ficheiro .h que cada .c inclui com #include "common.h". As "include guards"
 * (#ifndef/#define/#endif) evitam que seja incluído duas vezes.
 */
#ifndef COMMON_H
#define COMMON_H

#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

/* ------------------------------------------------------------------ */
/* Named pipes (o gestor cria-os, o simulador só os abre)             */
/* ------------------------------------------------------------------ */
#define PIPE_CARREGAMENTO "/tmp/pipe_carregamento"
#define PIPE_ALERTAS      "/tmp/pipe_alertas"

/*
 * Tamanho FIXO das mensagens de alerta.
 * Ideia: o posto escreve sempre TAM_MSG_ALERTA bytes (string + '\0' + lixo),
 * e o gestor lê sempre TAM_MSG_ALERTA bytes. Como uma escrita <= PIPE_BUF
 * (4096 no Linux) é atómica, nunca há mensagens misturadas nem cortadas.
 * (Alternativa: mensagens terminadas em '\n' e o gestor separa por linhas.)
 */
#define TAM_MSG_ALERTA 128

/* ------------------------------------------------------------------ */
/* Tempo simulado (secção 2.1 do enunciado)                           */
/* ------------------------------------------------------------------ */
/*
 * "24" significa: 1 minuto REAL de execução = 24 horas SIMULADAS.
 * Fórmula da energia (por cada leitura de potência recebida):
 *   energia_kWh_sim = potencia_kW * tempo_real_em_min * FATOR
 * Exemplo do enunciado: 100 kW * 1 min * 24 = 2400 kWh simulados.
 *
 * Os DOIS programas precisam de saber isto: o posto para converter a duração
 * da carga (em h simuladas) em segundos reais, e o gestor para converter cada
 * leitura de potência em energia.
 */
#define FATOR_H_SIM_POR_MIN_REAL 24.0

/* De quantos em quantos segundos REAIS o posto envia a potência ao gestor. */
#define INTERVALO_ENVIO_S 1

/* Duração (simulada, em horas) de uma carga: sorteada entre MIN e MAX. */
#define CARGA_MIN_H_SIM 1
#define CARGA_MAX_H_SIM 6

/* Manutenção: exatamente 45 s (enunciado, sleep(45)). */
#define DURACAO_MANUTENCAO_S 45

/* Probabilidade (em %) de um posto decidir entrar em manutenção em cada ciclo. */
#define PROB_MANUTENCAO_PERCENT 10

/* ------------------------------------------------------------------ */
/* Memória partilhada                                                 */
/* ------------------------------------------------------------------ */
#define MAX_POSTOS 64

typedef enum {
    ATIVO = 0,
    MANUTENCAO = 1
} EstadoPosto;

/* Uma entrada por posto (o enunciado pede: PID + estado). */
typedef struct {
    pid_t pid;            /* 0 = posto ainda não registado */
    EstadoPosto estado;
} Posto;

/*
 * Toda a zona partilhada num único struct.
 * O semáforo/mutex tem de estar DENTRO da zona partilhada (e inicializado
 * com pshared = 1) para que os vários processos o usem.
 */
typedef struct {
    sem_t mutex;
    int n_postos;
    Posto postos[MAX_POSTOS];
} MemoriaPartilhada;

#endif /* COMMON_H */
