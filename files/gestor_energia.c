/*
 * gestor_energia.c - "Servidor" de monitorização (enunciado, secção 3.1)
 *
 * Fluxo geral:
 *   1. instalar handler de SIGINT (Ctrl+C)
 *   2. criar os dois named pipes
 *   3. abri-los para leitura
 *   4. ciclo principal: esperar dados em qualquer dos pipes (select) e tratá-los
 *   5. ao terminar: fechar descritores e fazer unlink dos pipes
 *
 * Compilar: make    (ver Makefile)
 * Correr:   ./gestor_energia      (ANTES do simulador, noutro terminal)
 */
#include "common.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* Estado global do gestor                                            */
/* ------------------------------------------------------------------ */
/* Flag posta a 1 pelo handler de sinal. 'volatile sig_atomic_t' é o único
 * tipo que é seguro alterar dentro de um handler. */
static volatile sig_atomic_t terminar = 0;

static int fd_dados   = -1;    /* leitura de /tmp/pipe_carregamento */
static int fd_alertas = -1;    /* leitura de /tmp/pipe_alertas      */

static double energia_total_kwh = 0.0;   /* total acumulado (kWh simulados) */

/* O handler só levanta a flag. NÃO faças unlink/printf aqui dentro. */
static void tratar_sinal(int sig)
{
    (void)sig;
    terminar = 1;
}

/* ------------------------------------------------------------------ */
/* 1. Sinais                                                          */
/* ------------------------------------------------------------------ */
static int instalar_sinais(void)
{

    /*esta funcao define o nosso handler de sinais "tratar_sinal"
     *usando o sigemptyset para esvasiar a sa_mask fazendo que o mais nenhum sinal fica bloqueado para alem do proprio enquanto o handler corre
     *o sigaction associa o SIGINT e o SIGTERM ao nosso handler e se devolver -1 faz perror e return -1
     *
     *a sa_flags fica a 0 sem sa_restart, assim um sinal interrompe o select do ciclo principal fazendo que ele devolva -1 com EINTR
     *e é isso que permite o ciclo reparar na flag terminar
     */


    struct sigaction sa = {0};
    sa.sa_handler = tratar_sinal;
    sigemptyset(&sa.sa_mask);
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

/* ------------------------------------------------------------------ */
/* 2. Criação e abertura dos pipes                                    */
/* ------------------------------------------------------------------ */
static int criar_pipes(void)
{

    /*
     * esta funcao cria os nossos named pipes, com permissoes de leitura e escrita.
     * se o namedpipe já existir primeiro fazemos unlink e voltamos a criar o namedpipe
     * se existir outro erro qualquer retornamos -1
     */

    if (mkfifo(PIPE_CARREGAMENTO, 0666) == -1) {

        if (errno == EEXIST) {
            if (unlink(PIPE_CARREGAMENTO) == -1) {
                perror("unlink pipe carregamento");
                return -1;
            }

            if (mkfifo(PIPE_CARREGAMENTO, 0666) == -1) {
                perror("mkfifo - 2 vez pipe carregamento");
                return -1;
            }
        }else {
            perror("mkfifo - outro erro qualquer no pipe carregamento");
            return -1;
        }
    }


    if (mkfifo(PIPE_ALERTAS, 0666) == -1) {

        if (errno == EEXIST) {
            if (unlink(PIPE_ALERTAS) == -1) {
                perror("unlink pipe alertas");
                return -1;
            }

            if (mkfifo(PIPE_ALERTAS, 0666) == -1) {
                perror("mkfifo - 2 vez pipe alertas");
                return -1;
            }
        }else {
            perror("mkfifo - outro erro qualquer no pipe alertas");
            return -1;
        }
    }


    return 0;
}

static int abrir_pipes(void)
{

    /*
     * esta funcao abre os pipes para leitura, aqui decicimos abrir os pipes para leitura e escrita (O_RDWR)
     * se abrirmos os pipes apenas para leitura e nao há nenhum escritor o read ia devolver sempre 0 (EOF) e o select ia ficar num ciclo infinito a 100%cpu
     * e se fizermos o open apenas para read ia bloquear até aparecer um escritor e o gestor ficaria preso antes de chegar ao segundo pipe
     * na abertura da pipe "PIPE_CARREGAMENTO" se der erro ao abrir fecha tbm a "PIPE_ALERTAS".
     * garantindo que se houver algum erro as duas pipes ficam fechadas
     */

    fd_alertas = open (PIPE_ALERTAS, O_RDWR);
    if (fd_alertas == -1) {
        perror("problema a abrir pipe de alertas");
        return -1;
    }

    fd_dados = open (PIPE_CARREGAMENTO, O_RDWR);
    if (fd_dados == -1) {
        perror("problema a abrir pipe de dados sobre o carregamento");

        close(fd_alertas);
        fd_alertas = -1;
        return -1;
    }


    return 0;
}

/* ------------------------------------------------------------------ */
/* 3. Tratamento dos dados recebidos                                  */
/* ------------------------------------------------------------------ */
static void tratar_dados(void)
{

    /*
     * esta funcao faz read dos dados da pipe de carregamento, verificamos o valor de n,
     * se devolver -1 e se o erro for diferente EINTR imprimimos o erro e a funcao sai sem fazer mais nada
     * se o n vier com = 0 é o EOF, quer diser que nao tem nenhum escritor. o que nao é suposto acontecer pois abrimos as pipes com O_RDWR
     * portanto existe sempre pelomenos 1 escritor
     * se o valor do n for diferente do sizeof(potencia_kw) ignoramos essa leitura pois está imcompleta
     *
     *depois que ja tratamos todos os erros e verificamos que n == 4 entao calculamos a energia total
     *
     */

    int potencia_kw;
    ssize_t n = read(fd_dados, &potencia_kw, sizeof(potencia_kw));
    if (n == -1) {
        if (errno != EINTR)
            perror("tratar dados - problema no read da potencia kw");
        return;

    }else if (n == 0) {
        fprintf(stderr,"tratar dados - EOF não é suposto acontecer pois o pipe foi aberto com o O_RDWR. portanto supostamente há sempre um escritor\n");
        return;
    }else if (n != sizeof(potencia_kw)) {
        fprintf(stderr, "A leitura está imcompleta, o valor (%zd bytes) vai ser ignorado\n", n);
        return;
    }


    // chegando aqui ja sabemos que n == 4, portanto podemos tratar do resto da operação

    if (potencia_kw > 0 ) {
        energia_total_kwh += potencia_kw * (INTERVALO_ENVIO_S / 60.0) * FATOR_H_SIM_POR_MIN_REAL;
        fprintf(stdout,"Energia total fornecida: %.1f kWh | Potencia a ser fornecida: %d kw  \n",energia_total_kwh,potencia_kw);

    }
}

static void tratar_alerta(void)
{
    /*
     * nesta funcao nos tratamos dos alertas na "PIPE_ALERTAS", fazemos o read na pipe e fazemos as mesmas verificacoes de erros que na funcao tratar_dados
     * depois de passar pelas verificaçoes e de verificarmos se a ultima posicao do array msg ter o terminador de string "\0" escrevemos o alerta
     * (porque sem o terminador o printf continua a ler a memoria para alem do msg)
     */

    char msg[TAM_MSG_ALERTA];
    ssize_t n = read(fd_alertas, msg, sizeof(msg));
    if (n == -1) {
        if (errno != EINTR)
            perror("tratar alerta - erro no read de alertas ");
        return;
    }else if (n == 0) {
        fprintf(stderr,"tratar alerta - EOF não é suposto acontecer pois o pipe foi aberto com o O_RDWR. portanto supostamente há sempre um escritor\n");
        return;
    }else if (n != sizeof(msg)) {
        fprintf(stderr, "A leitura está imcompleta, o valor (%zd bytes) vai ser ignorado\n", n);
        return;
    }

    if (msg[TAM_MSG_ALERTA -1] == '\0') {
        printf("[ALERTA] %s \n", msg);
    }
}

/* ------------------------------------------------------------------ */
/* 4. Ciclo principal com select() (extra 10%)                        */
/* ------------------------------------------------------------------ */
static int ciclo_principal(void)
{
    /*
     * nesta funcao temos o ciclo que vai executar o ciclo do programa,
     * enquanto o programa nao for terminado, define um conjunto de File decriptors rfds com o tipo fd_set
     * adicionamos os FDs ao &rfds com FD_SET()
     *
     * depois descobrimos o maior File decriptor e defenimos como nfds + 1 (este é o primeiro armumento do select, fica como nfds +1
     * pois o select verifica todos dos FDs de 0 a nfds -1)
     *
     * agora com o select monitorizamos os File decriptors ao mesmo tempo, até que um deles tenha dados ou que chegue um sinal
     * (depois do select() os valores do rfds são modificados e apenas ficam os FDs que estao prontos para leitura)
     * com um if verificamos se o select deu erro (== -1) se o erno for EINTR continua o ciclo para voltar a testar a flag terminar. se nao faz return -1
     *
     * depois com FD_ISSET verificamos se as fifo estao prontas e chamamos as funçoes para tratar dos valores
     * (como o select altera o valor do rfds. no inicio do ciclo faz sempre FD_ZERO para limpar o conjunto
     * e adicionamos as FDs denovo ao rfds a cada iteracao do ciclo)
     *
     */

    while (!terminar) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd_dados, &rfds);
        FD_SET(fd_alertas, &rfds);
        int nfds = ((fd_dados > fd_alertas) ? fd_dados : fd_alertas) + 1;

        int r = select(nfds, &rfds, NULL, NULL, NULL);
        if (r == -1) {
            if (errno == EINTR) continue;
            perror("select"); return -1;
        }

        if (FD_ISSET(fd_dados, &rfds)) tratar_dados();
        if (FD_ISSET(fd_alertas, &rfds)) tratar_alerta();

    }

    return 0;

}

/* ------------------------------------------------------------------ */
/* 5. Limpeza                                                         */
/* ------------------------------------------------------------------ */
static void limpar(void)
{

    /*
     * nesta funcao nos verificamos se os File decriptors de dados e alertas sao != -1
     * depois fazemos close das FDs, se der erro escrevemos o valor do erro com o perror
     * no fim definimos o valor da FD = -1  assim quando o limpar for chamado nao vai fechar um numero de outro fd que pode pertencer a outro ficheiro
     *
     * de seguida fazemos unlink das named pipes se der errno != ENOENT, ou seja se nao achar o ficheiro no caminho indicado devolvemos o valor do erro com perror
     *
     */

    if (fd_dados != -1) {
        if (close(fd_dados) == -1) {
            perror("limpar - close pipe carregamento");
        }
        fd_dados = -1;
    }

    if (fd_alertas != -1) {
        if (close(fd_alertas) == -1) {
            perror("limpar - close pipe alertas");
        }
        fd_alertas = -1;
    }

    if (unlink(PIPE_CARREGAMENTO) == -1 && errno != ENOENT) {
        perror("limpar - unlink pipe carregamento");
    }

    if (unlink(PIPE_ALERTAS) == -1 && errno != ENOENT) {
        perror("limpar - unlink pipe alertas");
    }
}

int main(void)
{
    if (instalar_sinais() == -1)
        return EXIT_FAILURE;

    if (criar_pipes() == -1) {
        limpar();
        return EXIT_FAILURE;
    }
    if (abrir_pipes() == -1) {
        limpar();
        return EXIT_FAILURE;
    }

    printf("[GESTOR] A monitorizar. Ctrl+C para terminar.\n");



    int rc = ciclo_principal();

    printf("\n[GESTOR] A terminar (total: %.1f kWh simulados).\n", energia_total_kwh);
    limpar();

    return rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
