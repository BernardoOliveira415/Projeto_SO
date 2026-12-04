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
    /*
     * TODO:
     *  - declarar 'struct sigaction sa;' e pô-la a zeros (memset ou = {0})
     *  - sa.sa_handler = tratar_sinal;
     *  - sigemptyset(&sa.sa_mask);
     *  - NÃO usar SA_RESTART: queremos que o select() seja interrompido
     *    (devolve -1 com errno == EINTR) para o ciclo reparar na flag.
     *  - sigaction(SIGINT, &sa, NULL) e também para SIGTERM
     *  - verificar o retorno de sigaction (-1 = erro -> perror + return -1)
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
     * TODO: para cada um de PIPE_CARREGAMENTO e PIPE_ALERTAS:
     *  - mkfifo(caminho, 0666)
     *  - se devolver -1 E errno == EEXIST, não é erro grave: o pipe sobrou
     *    de uma execução anterior. Decide: reutilizar ou fazer unlink e
     *    voltar a criar (explica a decisão nos comentários/relatório).
     *  - qualquer outro erro: perror("mkfifo") e return -1
     *  - se o segundo mkfifo falhar, não te esqueças de apagar o primeiro.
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
     * TODO: abrir os dois pipes para LEITURA (fd_dados e fd_alertas).
     *
     * Cuidado com 2 problemas clássicos de FIFOs:
     *
     *  a) open(O_RDONLY) BLOQUEIA até aparecer um escritor. Se abrires o
     *     primeiro pipe assim, o gestor fica preso e nunca chega ao segundo.
     *
     *  b) Quando o último escritor fecha o pipe, read() devolve 0 (EOF) e o
     *     select() passa a dizer "pronto para leitura" SEMPRE -> ciclo
     *     infinito a 100% de CPU.
     *
     * Truque simples para os dois: abrir com O_RDWR. No Linux isto não
     * bloqueia, e como o próprio gestor conta como escritor, nunca há EOF.
     * (Alternativa: O_RDONLY | O_NONBLOCK + tratar read()==0 reabrindo o pipe.)
     * Decide e documenta a escolha.
     *
     * Verifica o retorno de cada open() (-1 -> perror + return -1).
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
     * Chamada quando select() diz que fd_dados tem dados.
     *
     * TODO:
     *  - int potencia_kw; ssize_t n = read(fd_dados, &potencia_kw, sizeof potencia_kw);
     *  - n == -1  -> se errno == EINTR ignora, senão perror
     *  - n == 0   -> EOF (não deve acontecer se usaste O_RDWR)
     *  - n != sizeof potencia_kw -> leitura parcial: decide como tratar
     *    (com escritas atómicas de 4 bytes não devia acontecer)
     *  - SÓ se potencia_kw > 0 (enunciado):
     *        energia_total_kwh += potencia_kw * (INTERVALO_ENVIO_S / 60.0)
     *                             * FATOR_H_SIM_POR_MIN_REAL;
     *        (confirma a fórmula com o exemplo 100 kW * 1 min * 24 = 2400)
     *  - imprimir, ex.:
     *        [DADOS] Energia total fornecida: %.1f kWh | [DADOS] Potência a ser fornecida: %d kW
     *
     * DECISÃO A DOCUMENTAR: o que é "Potência a ser fornecida"?
     *   (1) o último valor lido, ou
     *   (2) a soma das potências de todos os postos que estão a carregar agora?
     *   O enunciado não diz; a (2) exige o gestor saber quem enviou o quê,
     *   o que com um pipe partilhado de inteiros não é possível sem mudar o
     *   formato. Explica a tua escolha no relatório.
     *
     * Usa fflush(stdout) se printf não aparecer logo (ou termina com '\n').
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
     * Chamada quando select() diz que fd_alertas tem dados.
     *
     * TODO:
     *  - char msg[TAM_MSG_ALERTA];
     *  - ssize_t n = read(fd_alertas, msg, sizeof msg);
     *  - tratar -1 / 0 / parcial como em tratar_dados()
     *  - garantir terminador: msg[TAM_MSG_ALERTA - 1] = '\0';
     *  - imprimir com destaque, ex.: printf("[ALERTA] %s\n", msg);
     *    (podes usar códigos ANSI para cor: "\033[1;31m" ... "\033[0m")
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
     * TODO:
     *  while (!terminar) {
     *      fd_set rfds;
     *      FD_ZERO(&rfds);
     *      FD_SET(fd_dados, &rfds);
     *      FD_SET(fd_alertas, &rfds);
     *      int nfds = (maior dos dois fds) + 1;
     *
     *      // IMPORTANTE: select() ALTERA rfds, por isso reconstrói-o
     *      // a cada volta do ciclo (por isso está dentro do while).
     *      int r = select(nfds, &rfds, NULL, NULL, NULL);
     *
     *      if (r == -1) {
     *          if (errno == EINTR) continue;   // Ctrl+C: volta e testa 'terminar'
     *          perror("select"); return -1;
     *      }
     *      if (FD_ISSET(fd_dados, &rfds))   tratar_dados();
     *      if (FD_ISSET(fd_alertas, &rfds)) tratar_alerta();
     *  }
     *
     *
     *
     * Nota: os dois ifs são independentes (NÃO else if), porque os dois pipes
     * podem estar prontos ao mesmo tempo.
     *
     * Versão sem o extra de 10%: ler só de um pipe com read() bloqueante
     * deixaria o outro "à espera" -> é exatamente o que o enunciado quer evitar.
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
     * TODO:
     *  - se fd_dados / fd_alertas != -1: close() em cada um
     *  - unlink(PIPE_CARREGAMENTO); unlink(PIPE_ALERTAS);
     *    (ignora ENOENT; qualquer outro erro: perror)
     * Esta função deve poder ser chamada em QUALQUER ponto de falha do main.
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

    if (unlink(PIPE_CARREGAMENTO) == -1 && errno == ENOENT) {
        perror("limpar - unlink pipe carregamento");
    }

    if (unlink(PIPE_ALERTAS) == -1 && errno == ENOENT) {
        perror("limpar - unlink pipe alertas");
    }
}

int main(void)
{
    if (instalar_sinais() == -1)
        return EXIT_FAILURE;

    if (criar_pipes() == -1)
        return EXIT_FAILURE;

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
