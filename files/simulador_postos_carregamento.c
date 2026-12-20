/*
 * simulador_postos_carregamento.c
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

/* Potências (kW) de diferentes modelos de carros elétricos. */
static const int POTENCIAS_KW[] = { 3, 7, 11, 22, 50, 150 };
#define N_POTENCIAS ((int)(sizeof POTENCIAS_KW / sizeof POTENCIAS_KW[0]))

/* Flag de terminação (Ctrl+C). Os filhos herdam o handler do pai no fork(). */
static volatile sig_atomic_t terminar = 0;

static void tratar_sinal(int sig)
{
    (void)sig;
    terminar = 1;
}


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

    /*
     * nesta funcao insatalamos os sinais SIGINT e SIGTERM no handler(se der erro escrevemos o erro e return -1)
     * e ignoramos o SIGPIPE com a funcao signal() se der erro escrevemos o erro e tbm return -1
     *
     */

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


    /*
     * nesta funcao verificamos os argumentos, primeiro verificamos se temos um numer de argumentos diferentes de 2(se for verdade escrevemos o erro e return -1)
     * com a funcao strtol convertemos string(char *) para long int assim conseguimos verificar o "fim" do 2 argumento (n de postos)
     * e se tivermos "10abc" como argumento entao o fim dele será "a" ao invés de \0  o que é invalido
     *
     * deseguida se o strtol devolver LONG_MAX ou LONG_MIN qur diser que o valor que estamos a tentar converter é demasiado grande ou pequeno para caber num long
     * esse limite é definido na <limits.h>
     *
     * no fim verificamos se o valor do argumento é negativo ou superior ao MAX_POSTOS.
     * para nao aceitarmos valores negativos nem superiores aos limites definidos no MAX_POSTOS
     *
     *guardamos o (int) valor em *n e return 0 se passar em todas as nossas verificacoes
     */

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
    /*
     * nesta funcao estamos a criar a memoria partilhada com o mmap usando sizeof(MemoriaPartilhada) para calcular o tamanho em bytes da estrutura
     * e PROT_READ | PROT_WRITE para permitir ler e escrever
     *  MAP_SHARED | MAP_ANONYMOUS para indicar que é uma zona de memoria partilhada e que nao esta associada a nenhum ficheiro
     *
     *  depois de criar a *mem e de verificar que nao deu nenhum erro com MAP_FAILED
     *  inicializamos o mutex que esta dentro da Memoria pertilhada com sem_init passando o endereço de memoria do mutex
     *  e que vai ser usado entre processos e com um valor inicial de 1
     *  no fim return mem
     *
     */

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
    /*
     * nesta funcao removemos tudo o que criamos anteriormente com o sem_destroy para remover o mutex e munmap para remover o mapeamento de memoria partilhada
     */
    sem_destroy(&mem->mutex);
    munmap(mem, sizeof *mem);


}

static int abrir_pipes_escrita(int *fd_dados, int *fd_alertas)
{

    /*
     * nesta funcao abrimos os pipes para escrita com a funcao open() se o segundo open der erro fecha o primeiro antes de fazer return -1
     * se o errno == ENOENT devolve o erro avisando que tem que se iniciar o gestor primeiro o ENOENT indica que nao existe nenhum ficheiro no caminha especificado
     */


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

    /*
     * nesta funçao nós criamos os postos/childs
     * com um ciclo for nos corremos n vezes o fork()
     * se o fork der erro envia o sinal ao grupo de processos childs para terminarem
     * se nao devolver erro coloca a ctx do tipo ContextoPosto com os valores preenchidos na funçao posto_main()
     *
     */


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
    /*
     * nesta funcao temos um ciclo while, em que esperamos que todos os filhos terminem
     * se der erro com errno == ECHILD nao existe processos child, e da break
     * se der erro com errno == EINTR continua o ciclo
     */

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
