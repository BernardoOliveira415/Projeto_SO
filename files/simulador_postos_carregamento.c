/*
 * simulador_postos_carregamento.c (enunciado, secção 3.2)
 *
 * Uso: ./simulador_postos_carregamento <N>
 *
 * Estrutura do programa:
 *
 *   PAI  : valida N -> cria memória partilhada -> abre pipes -> fork() x N
 *          -> wait() por todos -> limpeza
 *
 *   FILHO (um por posto), em ciclo:
 *          1. Fornecimento : sorteia potência e duração; envia a potência ao
 *                            pipe de dados em intervalos regulares
 *          2. Sincronização: atualiza o seu estado na memória partilhada
 *          3. Manutenção   : por sorteio, marca-se em MANUTENCAO, dorme 45 s,
 *                            volta a ATIVO
 *          (em paralelo, vigia os irmãos para cumprir o Protocolo de Alerta)
 *
 * IMPORTANTE: o gestor_energia tem de estar a correr primeiro, porque é ele
 * que cria os pipes.
 */
#include "common.h"

#include <errno.h>
#include <semaphore.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Potências (kW) de diferentes modelos de carros elétricos. Podes alterar. */
static const int POTENCIAS_KW[] = { 3, 7, 11, 22, 50, 150 };
#define N_POTENCIAS ((int)(sizeof POTENCIAS_KW / sizeof POTENCIAS_KW[0]))

/* Flag de terminação (Ctrl+C). Os filhos herdam o handler do pai no fork(). */
static volatile sig_atomic_t terminar = 0;

static void tratar_sinal(int sig)
{
    (void)sig;
    terminar = 1;
}

/*
 * Tudo o que um posto precisa, agrupado num struct e passado por ponteiro.
 * (Em Go seria um struct com métodos; em C passas o ponteiro como 1.º argumento.)
 */
typedef struct {
    int indice;                      /* posição deste posto em mem->postos[] */
    int fd_dados;                    /* escrita em /tmp/pipe_carregamento    */
    int fd_alertas;                  /* escrita em /tmp/pipe_alertas         */
    MemoriaPartilhada *mem;          /* zona partilhada com os irmãos        */
    EstadoPosto vistos[MAX_POSTOS];  /* último estado que ESTE posto viu de
                                        cada irmão (para detetar mudanças)   */
} ContextoPosto;

/* ================================================================== */
/*  PARTE A - CÓDIGO DO FILHO (posto de carregamento)                 */
/* ================================================================== */

/* ---- Mutex da memória partilhada ---- */
static void mem_lock(ContextoPosto *ctx)
{
   

    while (sem_wait(&ctx->mem->mutex) == -1) {
        if (errno == EINTR) {
            continue;
        }
        perror("sem_wait");
        return;
    }


}

static void mem_unlock(ContextoPosto *ctx)
{

   if (sem_post(&ctx->mem->mutex) == -1) {
       perror("sem_post");

   }

}

/* ---- Comunicação ---- */
static int enviar_potencia(const ContextoPosto *ctx, int potencia_kw)
{


    ssize_t bytes;

    do {

        bytes = write(ctx->fd_dados, &potencia_kw, sizeof(int));

    } while (bytes == -1 && errno == EINTR);

        if (bytes == -1) {

            if (errno == EPIPE) {
                return -1;
            }
          perror("write");
            return -1;
        }


    return 0;
}

static int enviar_alerta(const ContextoPosto *ctx, pid_t pid_alterado, int entrou)
{

    char msg[TAM_MSG_ALERTA];
    memset(msg, 0 , sizeof(msg));



    if (entrou == 1) {
        snprintf(msg, sizeof (msg),"Aviso: %d entrou em manutenção",(int)pid_alterado);
    }
    if (entrou == 0){
        snprintf(msg, sizeof (msg),"Aviso: %d terminou manutenção",(int)pid_alterado);
    }

    ssize_t bytes;

    do {

        bytes = write(ctx->fd_alertas, msg, sizeof(msg));

    } while (bytes == -1 && errno != EINTR);

    if (bytes == -1) {

        if (errno == EPIPE) {
            return -1;
        }
        perror("write");
        return -1;
    }


    return 0;
}

/* ---- Memória partilhada: estado e eleição ---- */
static void sincronizar_estado(ContextoPosto *ctx, EstadoPosto novo)
{


    mem_lock(ctx);
    ctx->mem->postos[ctx->indice].estado = novo;
    mem_unlock(ctx);

}

static int eleger_reporter(const ContextoPosto *ctx, int indice_excluido)
{


     int eleito = -1;
    for (int j = 0; j < ctx->mem->n_postos; j++) {
        if (j == indice_excluido) {
            continue;
        }
        if (ctx->mem->postos[j].pid == 0 || ctx->mem->postos[j].estado != ATIVO) {
            continue;
        }

        if (eleito == -1) {
            eleito = j;
        }
        if(ctx->mem->postos[eleito].pid > ctx->mem->postos[j].pid) {
            eleito = j;
        }
    }
    return eleito;
}

static void verificar_alteracoes(ContextoPosto *ctx)
{

    mem_lock(ctx);
    for (int j = 0; j < ctx->mem->n_postos; j++) {
        if (j == ctx->indice) {
            continue;
        }
        if (ctx->mem->postos[j].pid == 0) {
            continue;
        }
        if ( ctx->mem->postos[j].estado != ctx->vistos[j]) {
            int eleito = eleger_reporter(ctx, j);
            if (eleito == ctx->indice) {
                enviar_alerta(ctx, ctx->mem->postos[j].pid, ctx->mem->postos[j].estado == MANUTENCAO);
            }
            ctx->vistos[j] = ctx->mem->postos[j].estado;
        }
    }
    mem_unlock(ctx);

}

/* ---- Fases do ciclo do posto ---- */
static int fase_fornecimento(ContextoPosto *ctx)
{

    int potencia_kw =POTENCIAS_KW[rand() % N_POTENCIAS];
    int dmax = CARGA_MAX_H_SIM;
    int dmin = CARGA_MIN_H_SIM;

    int duracao_h_sim =rand() % (dmax - dmin + 1) + dmin;

    double segundos_reais = duracao_h_sim / FATOR_H_SIM_POR_MIN_REAL * 60.0;

    int n_envios = segundos_reais / INTERVALO_ENVIO_S;
    int vezes = 0;
    while (!terminar && vezes <  n_envios) {
        if (enviar_potencia(ctx, potencia_kw) == -1) {
            return -1;
        }
        verificar_alteracoes(ctx);
        sleep(INTERVALO_ENVIO_S);

      vezes++;
    }

    return 0;
}

static int deve_entrar_em_manutencao(void)
{
    /* TODO: return (rand() % 100) < PROB_MANUTENCAO_PERCENT; */
    return (rand() % 100) < PROB_MANUTENCAO_PERCENT;

}

static void fase_manutencao(ContextoPosto *ctx)
{


    sincronizar_estado(ctx, MANUTENCAO);
    unsigned int restante = sleep(DURACAO_MANUTENCAO_S);
    if (restante > 0) {
        return;
    }
    sincronizar_estado(ctx, ATIVO);
    mem_lock(ctx);
    for (int j = 0; j < ctx->mem->n_postos; j++) {
        if ( ctx->mem->postos[j].estado != ctx->vistos[j]) {
            ctx->vistos[j] = ctx->mem->postos[j].estado;
        }
    }
    mem_unlock(ctx);
}

/* ---- Função principal do filho ---- */
static void posto_main(ContextoPosto *ctx)
{


    srand(time(NULL) ^ getpid());
    mem_lock(ctx);
    int i = ctx->indice;
    ctx->mem->postos[i].pid = getpid();
    ctx->mem->postos[i].estado = ATIVO;
    mem_unlock(ctx);


    for (int j = 0; j < ctx->mem->n_postos; j++) {

        ctx->vistos[j] = ATIVO;

    }

    while (!terminar) {
        if (fase_fornecimento(ctx) == -1) break;
        verificar_alteracoes(ctx);
        if (deve_entrar_em_manutencao()) fase_manutencao(ctx);
    }
    close(ctx->fd_alertas);
    close(ctx->fd_dados);

}

/* ================================================================== */
/*  PARTE B - CÓDIGO DO PAI                                           */
/* ================================================================== */

static int instalar_sinais(void)
{



    struct sigaction sa = {0};
    sa.sa_handler = tratar_sinal;
    sigemptyset(&sa.sa_mask);



    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        perror("ERRO signal SIGPIPE");
        return -1;
    }

    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("ERRO sigaction SIGINT");
        return -1;
    }

    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("ERRO sigaction SIGTERM");
        return -1;
    }

    return 0;
}

static int validar_argumento(int argc, char *argv[], int *n)
{


    *n = 0;

    if (argc != 2) {
        fprintf(stderr, "Uso: %s <n>\n", argv[0]);
        return -1;
    }

    char *fim;
    errno = 0;

    long int valor = strtol(argv[1], &fim, 10);

    if (*fim != '\0') {
        fprintf(stderr, "Erro: caracteres inválidos no argumento.\n");
        return -1;
    }

    if (errno == ERANGE ) {
        fprintf(stderr, "Erro: número demasiado grande ou pequeno.\n");
        return -1;
    }

    if (valor < 1 || valor > MAX_POSTOS) {
        fprintf(stderr, "Erro: valor fora dos limites permitidos.\n");
        return -1;
    }

    *n = (int) valor;

    return 0;
}

static MemoriaPartilhada *criar_memoria_partilhada(int n)
{


    MemoriaPartilhada *mem = mmap(NULL, sizeof(MemoriaPartilhada), PROT_READ | PROT_WRITE , MAP_SHARED | MAP_ANONYMOUS, -1, 0);

    if (mem == MAP_FAILED) {
        perror("Erro mmap");
        return NULL;
    }

    if (sem_init(&mem->mutex, 1, 1) == -1) {
        perror("Erro sim_init");
        munmap(mem, sizeof(MemoriaPartilhada));
        return NULL;
    }

    mem->n_postos = n;
    for (int i = 0; i < MAX_POSTOS; i++) {
        mem->postos[i].pid = 0;
        mem->postos[i].estado = ATIVO;
    }

    return mem;
}

static void destruir_memoria_partilhada(MemoriaPartilhada *mem)
{

    sem_destroy(&mem->mutex);
    munmap(mem, sizeof *mem);


}

static int abrir_pipes_escrita(int *fd_dados, int *fd_alertas)
{



    *fd_alertas = open (PIPE_ALERTAS, O_WRONLY);

    if (*fd_alertas == -1) {
        if (errno == ENOENT) {
            printf ("Arranque primeiro o gestor_energia.\n");
            return -1;
        }
    }

    *fd_dados = open (PIPE_CARREGAMENTO, O_WRONLY);

    if (*fd_dados == -1) {
        if (errno == ENOENT) {
            printf ("Arranque primeiro o gestor_energia.\n");
            close(*fd_alertas);
            *fd_alertas = -1;
            return -1;
        }
        perror("Erro abrir_pipes_escrita");
        close(*fd_alertas);
        *fd_alertas = -1;
        return -1;
    }



    return 0;
}

static int criar_postos(int n, MemoriaPartilhada *mem, int fd_dados, int fd_alertas)
{

        for (int i = 0; i < n; i++) {
            pid_t pid = fork();
            if (pid == -1) {
                perror("Erro fork");
                kill(0, SIGTERM);
                return -1;
            }
            if (pid == 0) {
                ContextoPosto ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.indice = i; ctx.fd_dados = fd_dados;
                ctx.fd_alertas = fd_alertas; ctx.mem = mem;
                posto_main(&ctx);
                _exit(EXIT_SUCCESS);
            }

        }

    return 0;
}

static void esperar_postos(void)
{


    while (1) {
        if(wait(NULL) > 0) {
            continue;
        }

        if (errno == ECHILD) {
            break;
        }

        if (errno == EINTR) {
            continue;
        }

        perror("wait");
        break;
    }
}


int main(int argc, char *argv[])
{
    int n;

    if (validar_argumento(argc, argv, &n) == -1)
        return EXIT_FAILURE;

    if (instalar_sinais() == -1)
        return EXIT_FAILURE;

    MemoriaPartilhada *mem = criar_memoria_partilhada(n);
    if (mem == NULL)
        return EXIT_FAILURE;

    int fd_dados = -1, fd_alertas = -1;
    if (abrir_pipes_escrita(&fd_dados, &fd_alertas) == -1) {
        destruir_memoria_partilhada(mem);
        return EXIT_FAILURE;
    }

    int rc = criar_postos(n, mem, fd_dados, fd_alertas);


    esperar_postos();

    if (fd_dados != -1)   close(fd_dados);
    if (fd_alertas != -1) close(fd_alertas);
    destruir_memoria_partilhada(mem);

    return rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
